#include "git_history.hpp"
#include "git_text.hpp"

#include <array>
#include <deque>
#include <map>
#include <set>

namespace temper::git_history {
namespace {
using namespace std;
namespace fs = filesystem;
constexpr size_t mib = 1024 * 1024;
constexpr size_t scan_limit = 2048, result_limit = 250;
struct Failure {
    const char *message;
    bool capped = false;
};

template <auto Free, class T> auto own(T *p) {
    return unique_ptr<T, decltype(Free)>(p, Free);
}

string hex(const git_oid &id) {
    char value[GIT_OID_MAX_HEXSIZE + 1]{};
    return git_oid_tostr(value, sizeof value, &id);
}

string safe(const char *raw, size_t limit) {
    if (!raw)
        return {};
    string_view bytes(raw);
    bool shortened = bytes.size() > limit;
    g_autofree char *clean = g_utf8_make_valid(raw, min(bytes.size(), limit));
    return git_text::visible(clean) + (shortened ? "…" : "");
}

bool literal(const string &path) {
    if (path.empty() || path.size() > 4095 || path.front() == '/' || path.find("//") != string::npos ||
        !local::valid_path("/" + path) || count(path.begin(), path.end(), '/') >= 64)
        return false;
    for (const auto &part : fs::path(path))
        if (part.empty() || part == "." || part == ".git")
            return false;
    return true;
}

struct Entry {
    git_filemode_t mode{};
    git_oid id{};
    bool directory() const { return mode == GIT_FILEMODE_TREE; }
    bool regular() const { return mode == GIT_FILEMODE_BLOB || mode == GIT_FILEMODE_BLOB_EXECUTABLE; }
    bool operator==(const Entry &other) const { return mode == other.mode && git_oid_equal(&id, &other.id); }
};

Entry entry(const git_tree_entry *e) {
    return e ? Entry{git_tree_entry_filemode(e), *git_tree_entry_id(e)} : Entry{};
}
Entry tree_of(const git_commit *commit) {
    return {GIT_FILEMODE_TREE, *git_commit_tree_id(commit)};
}

struct Repository {
    bool ready = git_libgit2_init() >= 0;
    git_repository *repo{};
    git_odb *db{};
    git_oid head{};
    string root;
    gint64 deadline = g_get_monotonic_time() + 6 * G_USEC_PER_SEC;
    size_t budget = 128 * mib;

    ~Repository() {
        if (ready) {
            git_odb_free(db);
            git_repository_free(repo);
            git_libgit2_shutdown();
        }
    }

    void open(const string &cwd, const string &path, bool exact) {
        if (!path.empty() && !literal(path))
            throw Failure{"Enter one literal repository-relative file path."};
        if (!ready || cwd.size() > 4095 || !local::valid_path(cwd))
            throw Failure{"A local working directory is required."};
        error_code ec;
        auto dir = fs::canonical(cwd, ec);
        if (ec || !fs::is_directory(dir, ec) ||
            git_repository_open_ext(&repo, dir.c_str(), exact ? GIT_REPOSITORY_OPEN_NO_SEARCH : 0, nullptr) ||
            git_repository_is_bare(repo) || !git_repository_workdir(repo) || git_repository_odb(&db, repo))
            throw Failure{"No readable local Git working tree here."};
        auto base = fs::canonical(git_repository_workdir(repo), ec);
        auto relative = dir.lexically_relative(base);
        if (ec || base == base.root_path() || relative.empty() || *relative.begin() == ".." ||
            *relative.begin() == ".git" || (exact && dir != base) || !local::valid_path(base.string()))
            throw Failure{"The selected repository is unavailable."};
        root = base.string();
        if (git_reference_name_to_id(&head, repo, "HEAD"))
            throw Failure{"No readable HEAD commit in this repository."};
    }

    void check() const {
        if (g_get_monotonic_time() >= deadline)
            throw Failure{"Git review stopped at the time limit.", true};
    }

    void reserve(const git_oid &id, git_object_t type, size_t limit) {
        check();
        git_object_t actual{};
        size_t bytes = 0;
        if (git_odb_read_header(&bytes, &actual, db, &id) || type != actual)
            throw Failure{"A required Git object is unavailable."};
        if (bytes > limit || bytes > budget)
            throw Failure{"Git review stopped at the object size or memory limit.", true};
        budget -= bytes;
    }

    auto commit(const git_oid &id) {
        reserve(id, GIT_OBJECT_COMMIT, mib);
        git_commit *c = nullptr;
        if (git_commit_lookup(&c, repo, &id))
            throw Failure{"Cannot read the commit."};
        return own<git_commit_free>(c);
    }

    auto tree(const git_oid &id) {
        reserve(id, GIT_OBJECT_TREE, 4 * mib);
        git_tree *t = nullptr;
        if (git_tree_lookup(&t, repo, &id))
            throw Failure{"Cannot read a Git directory."};
        return own<git_tree_free>(t);
    }

    string blob(const Entry &e, size_t limit = 4 * mib) {
        if (!e.mode)
            return {};
        if (e.mode == GIT_FILEMODE_COMMIT)
            return "Subproject commit " + hex(e.id) + "\n";
        reserve(e.id, GIT_OBJECT_BLOB, limit);
        git_blob *b = nullptr;
        if (git_blob_lookup(&b, repo, &e.id))
            throw Failure{"Cannot read a Git blob."};
        auto owner = own<git_blob_free>(b);
        if (!git_blob_rawsize(b))
            return {};
        return {static_cast<const char *>(git_blob_rawcontent(b)), size_t(git_blob_rawsize(b))};
    }

    Entry parent_tree(const git_commit *c) {
        auto *id = git_commit_parent_id(c, 0);
        return id ? tree_of(commit(*id).get()) : Entry{};
    }

    // No pathspec interpretation, filesystem fallback or symlink resolution.
    Entry file(Entry node, const string &path) {
        for (const auto &part : fs::path(path)) {
            if (!node.directory())
                return {};
            auto dir = tree(node.id);
            node = entry(git_tree_entry_byname(dir.get(), part.c_str()));
        }
        return node.directory() ? Entry{} : node;
    }

    // Breadth-first discovery follows every merge parent. Unlike a sorted
    // revwalk this never queues the entire ancestry before the first result.
    void walk(auto visit) {
        deque<git_oid> todo{head};
        set<string> seen{hex(head)};
        size_t count = 0;
        while (!todo.empty()) {
            if (++count > scan_limit)
                throw Failure{"History stopped after 2048 reachable commits.", true};
            auto c = commit(todo.front());
            todo.pop_front();
            if (visit(c.get()))
                return;
            for (unsigned i = 0; i < git_commit_parentcount(c.get()); ++i) {
                auto id = *git_commit_parent_id(c.get(), i);
                if (seen.emplace(hex(id)).second)
                    todo.push_back(id);
                if (seen.size() > 2 * scan_limit || i > 64)
                    throw Failure{"History stopped at the merge ancestry limit.", true};
            }
        }
    }

    auto select(const string &text) {
        git_oid id{};
        if (text.size() != GIT_OID_MAX_HEXSIZE || git_oid_fromstrn(&id, text.c_str(), text.size()))
            throw Failure{"Select a full commit ID from history."};
        bool found = false;
        walk([&](git_commit *c) { return found = git_oid_equal(&id, git_commit_id(c)); });
        if (!found)
            throw Failure{"This commit is not reachable from the current HEAD."};
        return commit(id);
    }
};

struct Reader {
    Repository repo;
    Detail out;
    size_t lines = 0, entries = 0, name_bytes = 0;

    void append(const string &line) {
        repo.check();
        if (line.size() > 32768 || ++lines > 20000 || out.text.size() + line.size() + 1 > 2 * mib)
            throw Failure{"Preview truncated at the display limit.", true};
        out.text += line + "\n";
    }

    void compare(const string &path, Entry a, Entry b) {
        if (a == b)
            return;
        if (out.files == 500)
            throw Failure{"Patch stopped after 500 changed files.", true};
        ++out.files;
        auto name = git_text::visible(path);
        append("diff --git a/" + name + " b/" + name);
        if (a.mode != b.mode) {
            auto mode = [](int bits) {
                char value[16]{};
                g_snprintf(value, sizeof value, "%06o", unsigned(bits));
                return string(value);
            };
            append("mode " + mode(a.mode) + " -> " + mode(b.mode));
        }
        append("--- " + (a.mode ? "a/" + name : "/dev/null"));
        append("+++ " + (b.mode ? "b/" + name : "/dev/null"));
        if (!git_oid_equal(&a.id, &b.id) &&
            !git_text::render(
                repo.blob(a), repo.blob(b), [this](const string &line) { append(line); }, out.added,
                out.removed))
            out.notice = "Binary or non-UTF-8 content omitted.";
    }

    void directory(const string &prefix, Entry a, Entry b, size_t depth = 0) {
        if (a == b)
            return;
        if (depth >= 64)
            throw Failure{"Patch stopped at the directory depth limit.", true};
        map<string, array<Entry, 2>> children;
        auto add = [&](Entry parent, unsigned side) {
            if (!parent.directory())
                return;
            auto tree = repo.tree(parent.id);
            if ((entries += git_tree_entrycount(tree.get())) > 40000)
                throw Failure{"Patch stopped at the path count limit.", true};
            for (size_t i = 0; i < git_tree_entrycount(tree.get()); ++i) {
                if (i % 256 == 0)
                    repo.check();
                auto *e = git_tree_entry_byindex(tree.get(), i);
                string name = git_tree_entry_name(e);
                if ((name_bytes += name.size()) > 8 * mib)
                    throw Failure{"Patch stopped at the file name size limit.", true};
                if (name.find('/') != string::npos || name.size() + prefix.size() > 4095 || !literal(name))
                    throw Failure{"Patch stopped at an unsafe file name.", true};
                children[name][side] = entry(e);
            }
        };
        add(a, 0);
        add(b, 1);
        for (const auto &[name, pair] : children) {
            auto [old, next] = pair;
            if (old == next)
                continue;
            auto path = prefix + name;
            if (old.directory() || next.directory())
                directory(path + "/", old, next, depth + 1);
            compare(path, old.directory() ? Entry{} : old, next.directory() ? Entry{} : next);
        }
    }

    static int line_count(const string &text) {
        return int(count(text.begin(), text.end(), '\n')) + (!text.empty() && !text.ends_with('\n'));
    }

    // A zero-context hunk changes every line in its new range. Between
    // hunks, the original and new ranges must have identical lengths.
    // Return the parent line for each unchanged line, or -1 for an edit.
    vector<int> trace(const string &older, const string &newer) {
        git_diff_options options{};
        git_diff_options_init(&options, GIT_DIFF_OPTIONS_VERSION);
        options.context_lines = 0;
        git_patch *raw = nullptr;
        if (git_patch_from_buffers(&raw, older.data(), older.size(), nullptr, newer.data(), newer.size(),
                                   nullptr, &options) ||
            !raw)
            throw Failure{"Cannot compare file versions."};
        auto patch = own<git_patch_free>(raw);
        repo.check();
        int old_size = line_count(older), new_size = line_count(newer);
        vector<int> mapping(new_size, -1);
        int a = 0, b = 0;
        auto copy = [&](int old_end, int new_end) {
            if (old_end < a || new_end < b || old_end > old_size || new_end > new_size ||
                old_end - a != new_end - b)
                throw Failure{"Invalid Git line ranges."};
            while (b < new_end)
                mapping[b++] = a++;
        };
        for (size_t hunk = 0; hunk < git_patch_num_hunks(raw); ++hunk) {
            const git_diff_hunk *h = nullptr;
            size_t count = 0;
            if (git_patch_get_hunk(&h, &count, raw, hunk))
                throw Failure{"Cannot read Git line history."};
            // A zero-length range names the preceding line, not the next one.
            copy(h->old_start - (h->old_lines > 0), h->new_start - (h->new_lines > 0));
            a += h->old_lines;
            b += h->new_lines;
        }
        copy(old_size, new_size);
        return mapping;
    }

    void annotate(const git_commit *selected, const string &path) {
        if (path.empty())
            throw Failure{"Enter the repository-relative path of one file."};
        auto file = repo.file(tree_of(selected), path);
        if (!file.regular())
            throw Failure{"This is not a regular file at the selected commit."};
        auto data = repo.blob(file, 256 * 1024);
        if (git_text::binary(data))
            throw Failure{"Binary or non-UTF-8 files cannot be annotated."};
        if (data.empty())
            throw Failure{"This file is empty."};
        int n = line_count(data);
        if (n > 4096)
            throw Failure{"Blame is limited to files of 4096 lines or fewer.", true};

        // Walk only the requested literal path. git_blame_file can interpret
        // metacharacters as a pathspec and has no callback for cancellation.
        vector<int> positions(n);
        vector<string> origins(n);
        for (int i = 0; i < n; ++i)
            positions[i] = i;
        auto stamp = [](const git_commit *c) {
            auto *author = git_commit_author(c);
            return hex(*git_commit_id(c)) + "  " + safe(author ? author->name : "Unknown", 128);
        };
        auto current = repo.commit(*git_commit_id(selected));
        auto newer = data;
        int unresolved = n;
        for (unsigned i = 1; unresolved && git_commit_parentcount(current.get()); ++i) {
            if (i == 128 || repo.budget < 2 * mib) {
                out.notice = "History limited. Older lines are attributed to the boundary commit.";
                break;
            }
            if (git_commit_parentcount(current.get()) > 1)
                out.notice = "Showing first-parent attribution through merges.";
            auto previous = repo.commit(*git_commit_parent_id(current.get(), 0));
            auto version = repo.file(tree_of(previous.get()), path);
            if (!version.regular())
                break;
            if (!git_oid_equal(&file.id, &version.id)) {
                auto older = repo.blob(version, 256 * 1024);
                if (git_text::binary(older) || line_count(older) > 4096)
                    throw Failure{"An earlier file version exceeds the text blame limits.", true};
                auto mapping = trace(older, newer);
                auto label = stamp(current.get());
                for (int row = 0; row < n; ++row) {
                    if (positions[row] < 0)
                        continue;
                    positions[row] = mapping.at(positions[row]);
                    if (positions[row] < 0) {
                        origins[row] = label;
                        --unresolved;
                    }
                }
                newer = std::move(older);
            }
            file = version;
            current = std::move(previous);
        }
        auto boundary = stamp(current.get());
        out.files = 1;
        size_t offset = 0;
        for (int i = 0; i < n; ++i) {
            auto end = data.find('\n', offset);
            if (end == string::npos)
                end = data.size();
            if (end - offset > 8192)
                throw Failure{"Blame truncated at a long line.", true};
            append(to_string(i + 1) + "  " + (positions[i] < 0 ? origins[i] : boundary) + "  " +
                   git_text::visible(string_view(data).substr(offset, end - offset)));
            offset = end + 1;
        }
    }
};
} // namespace

History log(const string &cwd, const string &query, const string &path) {
    Repository repo;
    History result;
    try {
        if (query.size() > 512 || !g_utf8_validate(query.data(), query.size(), nullptr))
            throw Failure{"Use a UTF-8 history query of up to 512 bytes."};
        repo.open(cwd, path, false);
        result.root = repo.root;
        result.head = hex(repo.head);
        auto folded = local::fold(query);
        auto matches = [&](const char *value) {
            if (!value)
                return false;
            g_autofree char *text = g_utf8_make_valid(value, -1);
            return local::fold(text).find(folded) != string::npos;
        };
        repo.walk([&](git_commit *c) {
            auto *author = git_commit_author(c);
            auto id = hex(*git_commit_id(c));
            const char *name = author ? author->name : "Unknown";
            const char *summary = git_commit_summary(c);
            if (!folded.empty() && id.find(folded) == string::npos && !matches(summary) && !matches(name))
                return false;
            if (!path.empty() && repo.file(tree_of(c), path) == repo.file(repo.parent_tree(c), path))
                return false;
            if (result.items.size() == result_limit)
                throw Failure{"Showing the first 250 matching commits.", true};
            g_autoptr(GDateTime) date = g_date_time_new_from_unix_utc(git_commit_time(c));
            g_autofree char *text = date ? g_date_time_format(date, "%Y-%m-%d %H:%M UTC") : nullptr;
            result.items.push_back({id, safe(summary, 512), safe(name, 128), text ? text : ""});
            return false;
        });
    } catch (const Failure &error) {
        result.notice = error.message;
        result.capped = error.capped;
        if (!error.capped)
            result.items.clear();
    } catch (...) {
        result.notice = "Cannot read Git history.";
        result.items.clear();
    }
    return result;
}

namespace {
Detail detail(const string &root, const string &id, const string &path, bool lines) {
    Reader r;
    try {
        r.repo.open(root, path, true);
        auto selected = r.repo.select(id);
        if (lines)
            r.annotate(selected.get(), path);
        else {
            auto old = r.repo.parent_tree(selected.get()), next = tree_of(selected.get());
            if (path.empty())
                r.directory("", old, next);
            else
                r.compare(path, r.repo.file(old, path), r.repo.file(next, path));
            if (!r.out.files)
                r.out.notice = "No changes relative to the first parent.";
        }
    } catch (const Failure &error) {
        r.out.notice = error.message;
    } catch (const runtime_error &error) {
        r.out.notice = safe(error.what(), 256);
    } catch (...) {
        r.out.notice = "Cannot read the selected commit.";
    }
    return std::move(r.out);
}
} // namespace

Detail patch(const string &root, const string &id, const string &path) {
    return detail(root, id, path, false);
}
Detail blame(const string &root, const string &id, const string &path) {
    return detail(root, id, path, true);
}
} // namespace temper::git_history
