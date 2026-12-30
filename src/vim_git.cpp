#include "vim_git.hpp"
#include "git_text.hpp"

#include <cerrno>
#include <charconv>
#include <dirent.h>
#include <map>
#include <optional>
#include <sys/stat.h>

namespace temper::vim_git {
namespace {
using namespace std;
namespace fs = filesystem;
constexpr size_t mib = 1024 * 1024;
constexpr size_t max_paths = 20000;
constexpr auto invalid = "Choose a local branch, tag, remote-tracking ref or full commit ID.";
constexpr auto limit = "Git comparison stopped at the size or path limit.";
constexpr auto special = "Skipped a link, special file, nested repository or sparse path.";
constexpr auto stale = "The repository changed during comparison. Refresh to try again.";
struct Failure {
    const char *message;
    bool capped = false;
};
struct Skip {
    const char *message = special;
};
template <auto Free, class T> auto own(T *p) {
    return unique_ptr<T, decltype(Free)>(p, Free);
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

bool regular(unsigned mode) {
    return mode == GIT_FILEMODE_BLOB || mode == GIT_FILEMODE_BLOB_EXECUTABLE;
}

// libgit2 reads these metadata files itself. Refuse special files rather
// than letting a FIFO, symlink or oversized rules file block the picker.
bool metadata(const fs::path &path, off_t max = 256 * 1024, bool ref = false) {
    local::Fd fd{local::lookup(path)};
    if (fd.fd < 0 && errno == ENOENT)
        return true;
    // A branch named "origin" can coexist with "origin/main" in another
    // namespace. The path for the other candidate can be a directory or
    // have a non-directory ancestor. Never follow either through libgit2.
    if (ref && fd.fd < 0 && errno == ENOTDIR)
        return false;
    struct stat st{};
    if (fd.fd < 0 || fstat(fd.fd, &st))
        throw Failure{"Cannot safely read Git metadata or ignore rules."};
    if (ref && S_ISDIR(st.st_mode))
        return false;
    if (!S_ISREG(st.st_mode) || st.st_size < 0 || st.st_size > max)
        throw Failure{"Cannot safely read Git metadata or ignore rules."};
    return true;
}

struct Entry {
    git_oid id{};
    unsigned mode = 0;
};

struct Project {
    bool ready = git_libgit2_init() >= 0;
    git_repository *repo{};
    git_odb *db{};
    git_index *index{};
    GCancellable *cancel{};
    gint64 deadline = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
    size_t budget = 128 * mib, visited = 0, names = 0, skipped = 0;
    string root, prefix, common, oid;
    map<string, Entry> entries;
    explicit Project(GCancellable *cancel) : cancel(cancel) {}
    ~Project() {
        if (ready) {
            git_index_free(index);
            git_odb_free(db);
            git_repository_free(repo);
            git_libgit2_shutdown();
        }
    }
    void check() const {
        if (cancel && g_cancellable_is_cancelled(cancel))
            throw Failure{"Cancelled"};
        if (g_get_monotonic_time() >= deadline)
            throw Failure{"Git comparison stopped at the time limit.", true};
    }
    void charge(size_t n) {
        check();
        if (n > budget)
            throw Failure{limit, true};
        budget -= n;
    }

    void open(const string &cwd) {
        check();
        if (!ready || cwd.size() > 4095 || !local::valid_path(cwd))
            throw Failure{"Choose an absolute local project directory."};
        fs::path dir = fs::path(cwd).lexically_normal();
        if (!dir.has_filename())
            dir = dir.parent_path();
        for (const auto &part : dir)
            if (part == ".git")
                throw Failure{"Choose a working directory outside Git metadata."};
        root = dir;
        local::Fd pin{local::lookup(root)};
        struct stat st{};
        if (pin.fd < 0 || fstat(pin.fd, &st) || !S_ISDIR(st.st_mode))
            throw Failure{"Choose a project directory without symbolic links."};

        auto top = dir;
        while (top != top.root_path()) {
            if (!lstat((top / ".git").c_str(), &st)) {
                if (!S_ISDIR(st.st_mode) && !(S_ISREG(st.st_mode) && st.st_size <= 4096))
                    throw Failure{"Cannot safely read this repository."};
                if (S_ISDIR(st.st_mode)) {
                    metadata(top / ".git/config", mib);
                    metadata(top / ".git/HEAD");
                    metadata(top / ".git/commondir");
                }
                break;
            }
            if (errno != ENOENT)
                throw Failure{"Cannot inspect this repository."};
            top = top.parent_path();
        }
        error_code ec;
        if (top == top.root_path() ||
            git_repository_open_ext(&repo, top.c_str(), GIT_REPOSITORY_OPEN_NO_SEARCH, nullptr) ||
            git_repository_is_bare(repo) || !git_repository_workdir(repo) ||
            fs::canonical(git_repository_workdir(repo), ec) != top || ec || !git_repository_commondir(repo) ||
            git_repository_odb(&db, repo))
            throw Failure{"No readable local Git working tree here."};
        common = git_repository_commondir(repo);
        if (top != dir) {
            prefix = dir.lexically_relative(top);
            if (!literal(prefix))
                throw Failure{"Choose a project inside this working tree."};
            prefix += '/';
        }
        metadata(fs::path(git_repository_path(repo)) / "HEAD");
        metadata(fs::path(common) / "packed-refs", 16 * mib);
        metadata(fs::path(common) / "info/exclude");
        for (auto parent = dir;; parent = parent.parent_path()) {
            metadata(parent / ".gitignore");
            if (parent == top)
                break;
        }
        git_config *config = nullptr;
        if (git_repository_config_snapshot(&config, repo))
            throw Failure{"Cannot read Git configuration."};
        auto holder = own<git_config_free>(config);
        git_buf buf{};
        auto rc = git_config_get_path(&buf, config, "core.excludesfile");
        string excludes = buf.ptr ? buf.ptr : "";
        git_buf_dispose(&buf);
        if (!rc && !excludes.empty()) {
            if (!local::valid_path(excludes))
                throw Failure{"Cannot safely read the configured Git ignore file."};
            if (excludes != "/dev/null")
                metadata(excludes);
        } else if (rc && rc != GIT_ENOTFOUND)
            throw Failure{"Cannot read Git ignore configuration."};
        if (git_repository_item_path(&buf, repo, GIT_REPOSITORY_ITEM_INDEX))
            throw Failure{"Cannot locate the Git index."};
        string index_name = buf.ptr;
        git_buf_dispose(&buf);
        metadata(index_name, 16 * mib);
        if (git_repository_index(&index, repo) || git_index_entrycount(index) > 200000)
            throw Failure{"The Git index is unavailable or too large."};
    }

    // The only symbolic names we resolve are HEAD and exact refs in these
    // namespaces. No revision language, reflogs, abbreviated IDs or fetches.
    optional<git_oid> lookup(string name) {
        bool head = name == "HEAD";
        for (int i = 0; i < 8; ++i) {
            if (name != "HEAD") {
                int valid = 0;
                if (name.size() > 1024 || !literal(name) ||
                    !(name.starts_with("refs/heads/") || name.starts_with("refs/tags/") ||
                      name.starts_with("refs/remotes/")) ||
                    git_reference_name_is_valid(&valid, name.c_str()) || !valid)
                    throw Failure{invalid};
                if (!metadata(fs::path(common) / name, 4096, true))
                    return nullopt;
            }
            git_reference *raw = nullptr;
            int rc = git_reference_lookup(&raw, repo, name.c_str());
            if (rc == GIT_ENOTFOUND && (!i || (head && i == 1 && name.starts_with("refs/heads/"))))
                return nullopt;
            if (rc)
                throw Failure{invalid};
            auto holder = own<git_reference_free>(raw);
            if (auto *id = git_reference_target(raw))
                return *id;
            auto *target = git_reference_symbolic_target(raw);
            if (!target || !string_view(target).starts_with("refs/"))
                throw Failure{invalid};
            name = target;
        }
        throw Failure{invalid};
    }

    git_object_t object(const git_oid &id, size_t max) {
        git_object_t type{};
        size_t size{};
        if (git_odb_read_header(&size, &type, db, &id))
            throw Failure{"A required Git object is unavailable."};
        if (size > max)
            throw Failure{limit, true};
        charge(size);
        return type;
    }

    optional<git_oid> resolve(const string &ref) {
        if (ref.empty() || ref.size() > 512 || ref[0] == '-' || !literal(ref) ||
            !ranges::all_of(ref, [](unsigned char c) {
                return c >= 128 || g_ascii_isalnum(c) || c == '_' || c == '-' || c == '.' || c == '+' ||
                       c == '/';
            }))
            throw Failure{invalid};
        git_oid id{};
        bool exact = ref.size() == GIT_OID_MAX_HEXSIZE && !git_oid_fromstrn(&id, ref.data(), ref.size());
        if (!exact) {
            optional<git_oid> found;
            if (ref == "HEAD" || ref.starts_with("refs/")) {
                found = lookup(ref);
                if (!found && ref == "HEAD" && git_repository_head_unborn(repo) == 1)
                    return nullopt;
            } else {
                for (auto base : {"refs/heads/", "refs/tags/", "refs/remotes/"})
                    if (auto candidate = lookup(base + ref)) {
                        if (found)
                            throw Failure{"Ambiguous name. Use refs/heads/, refs/tags/ or refs/remotes/."};
                        found = candidate;
                    }
            }
            if (!found)
                throw Failure{invalid};
            id = *found;
        }
        for (int i = 0; i < 8; ++i) {
            auto type = object(id, mib);
            if (type == GIT_OBJECT_COMMIT) {
                git_commit *commit = nullptr;
                if (git_commit_lookup(&commit, repo, &id))
                    throw Failure{invalid};
                auto holder = own<git_commit_free>(commit);
                char hex[GIT_OID_MAX_HEXSIZE + 1]{};
                oid = git_oid_tostr(hex, sizeof hex, &id);
                return *git_commit_tree_id(commit);
            }
            git_tag *tag = nullptr;
            if (exact || type != GIT_OBJECT_TAG || git_tag_lookup(&tag, repo, &id))
                throw Failure{invalid};
            auto holder = own<git_tag_free>(tag);
            id = *git_tag_target_id(tag);
        }
        throw Failure{invalid};
    }

    Entry &entry(const string &name) {
        auto [it, inserted] = entries.try_emplace(name);
        if (inserted && (entries.size() > max_paths || (names += name.size()) > 8 * mib))
            throw Failure{limit, true};
        return it->second;
    }
    auto tree(const git_oid &id) {
        git_tree *raw = nullptr;
        if (object(id, 4 * mib) != GIT_OBJECT_TREE || git_tree_lookup(&raw, repo, &id))
            throw Failure{"Cannot read the commit tree."};
        return own<git_tree_free>(raw);
    }
    void collect(const git_oid &id, const string &base) {
        auto dir = tree(id);
        for (size_t i = 0; i < git_tree_entrycount(dir.get()); ++i) {
            check();
            if (++visited > max_paths)
                throw Failure{limit, true};
            auto *e = git_tree_entry_byindex(dir.get(), i);
            auto name = base + git_tree_entry_name(e);
            if (!literal(name)) {
                ++skipped;
                continue;
            }
            auto mode = git_tree_entry_filemode(e);
            if (mode == GIT_FILEMODE_TREE)
                collect(*git_tree_entry_id(e), name + "/");
            else
                entry(name) = {*git_tree_entry_id(e), mode};
        }
    }
    void baseline(const string &ref, const string &one = {}) {
        auto id = resolve(ref);
        if (!id)
            return;
        auto path = prefix + one;
        if (one.empty() && !path.empty())
            path.pop_back();
        unsigned mode = GIT_FILEMODE_TREE;
        if (!path.empty())
            for (auto &component : fs::path(path)) {
                if (mode != GIT_FILEMODE_TREE)
                    return;
                auto dir = tree(*id);
                auto *e = git_tree_entry_byname(dir.get(), component.c_str());
                if (!e)
                    return;
                id = *git_tree_entry_id(e);
                mode = git_tree_entry_filemode(e);
            }
        if (!one.empty()) {
            if (mode != GIT_FILEMODE_TREE)
                entry(one) = {*id, mode};
        } else if (mode == GIT_FILEMODE_TREE)
            collect(*id, {});
    }
    bool ignored(const string &name) const {
        int ignore = 0;
        if (git_ignore_path_is_ignored(&ignore, repo, name.c_str()))
            throw Failure{"Cannot evaluate Git ignore rules."};
        return ignore != 0;
    }
    bool nested(int fd) const {
        struct stat st{};
        return !fstatat(fd, ".git", &st, AT_SYMLINK_NOFOLLOW) || errno != ENOENT;
    }

    // Only enumerate working files here. Index entries determine tracking,
    // never the compared bytes. A tracked file may live below an ignored dir.
    void directory(int fd, const string &base) {
        local::Fd input{openat(fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
        DIR *raw = input.fd < 0 ? nullptr : fdopendir(input.fd);
        if (!raw)
            throw Failure{"Cannot read the project directory."};
        input.fd = -1;
        unique_ptr<DIR, int (*)(DIR *)> owner(raw, closedir);
        for (;;) {
            check();
            errno = 0;
            auto *item = readdir(raw);
            if (!item) {
                if (errno)
                    throw Failure{stale};
                return;
            }
            string name = item->d_name;
            if (name == "." || name == ".." || name == ".git")
                continue;
            if (++visited > max_paths * 2)
                throw Failure{limit, true};
            auto path = base + name;
            if (!literal(path) || root.size() + path.size() >= 4095) {
                ++skipped;
                continue;
            }
            local::Fd child{openat(fd, name.c_str(), O_PATH | O_NOFOLLOW | O_CLOEXEC)};
            struct stat st{};
            if (child.fd < 0 || fstat(child.fd, &st))
                throw Failure{stale};
            if (S_ISDIR(st.st_mode)) {
                if (nested(child.fd)) {
                    ++skipped;
                    continue;
                }
                metadata(fs::path(root) / path / ".gitignore");
                auto key = prefix + path;
                size_t index_pos{};
                if (git_index_find_prefix(&index_pos, index, (key + "/").c_str()) && ignored(key))
                    continue;
                directory(child.fd, path + "/");
            } else if (S_ISREG(st.st_mode))
                entry(path);
            else if (!entries.contains(path))
                ++skipped;
        }
    }

    string read_file(int pinned, const struct stat &st) {
        if (st.st_size < 0 || st.st_size > off_t(4 * mib))
            throw Skip{"Working file exceeds 4 MiB."};
        charge(size_t(st.st_size));
        local::Fd fd{
            ::open(("/proc/self/fd/" + to_string(pinned)).c_str(), O_CLOEXEC | O_RDONLY | O_NONBLOCK)};
        if (fd.fd < 0)
            throw Skip{"Cannot read the working file."};
        string bytes(size_t(st.st_size) + 1, '\0');
        size_t pos = 0;
        while (pos < bytes.size()) {
            auto n = read(fd.fd, bytes.data() + pos, bytes.size() - pos);
            if (n < 0 && errno == EINTR)
                continue;
            if (n < 0)
                throw Skip{"Cannot read the working file."};
            if (!n)
                break;
            pos += size_t(n);
        }
        struct stat end{};
        if (pos != size_t(st.st_size) || fstat(fd.fd, &end) || st.st_size != end.st_size ||
            st.st_ctim.tv_sec != end.st_ctim.tv_sec || st.st_ctim.tv_nsec != end.st_ctim.tv_nsec)
            throw Failure{stale};
        bytes.resize(pos);
        return bytes;
    }

    string original(const Entry &base) {
        if (!base.mode)
            return {};
        git_blob *raw = nullptr;
        if (object(base.id, 4 * mib) != GIT_OBJECT_BLOB || git_blob_lookup(&raw, repo, &base.id))
            throw Failure{"Cannot read the original file."};
        auto holder = own<git_blob_free>(raw);
        auto size = size_t(git_blob_rawsize(raw));
        return size ? string(static_cast<const char *>(git_blob_rawcontent(raw)), size) : string{};
    }

    // A direct preview undergoes the same path checks even if it was never
    // listed. Check every parent before evaluating ignores or reading data.
    char compare(const string &path, const Entry &base, string *content = nullptr) {
        check();
        if (base.mode && !regular(base.mode))
            throw Skip{};
        auto key = prefix + path;
        auto *tracked = git_index_get_bypath(index, key.c_str(), 0);
        if (tracked && (!regular(tracked->mode) || tracked->path != key ||
                        (tracked->flags_extended & GIT_INDEX_ENTRY_EXTENDED_FLAGS)))
            throw Skip{};
        if (!tracked)
            for (int i = 1; i <= 3; ++i)
                if (git_index_get_bypath(index, key.c_str(), i))
                    return '!';
        local::Fd file{local::lookup(root)};
        auto full = fs::path(root);
        for (const auto &component : fs::path(path)) {
            if (file.fd < 0 || (full != root && nested(file.fd)))
                throw Skip{};
            if (!tracked && full != root)
                metadata(full / ".gitignore");
            full /= component;
            int next = openat(file.fd, component.c_str(), O_PATH | O_NOFOLLOW | O_CLOEXEC);
            if (next < 0) {
                if (errno != ENOENT)
                    throw Skip{};
                return base.mode ? 'D' : 0;
            }
            close(file.fd);
            file.fd = next;
        }
        struct stat st{};
        if (fstat(file.fd, &st) || !S_ISREG(st.st_mode))
            throw Skip{};
        if (!tracked && ignored(key))
            return 0;
        if (!base.mode && !content)
            return tracked ? 'A' : '?';
        string bytes = read_file(file.fd, st);
        git_oid id{};
        if (git_odb_hash(&id, bytes.data(), bytes.size(), GIT_OBJECT_BLOB))
            throw Failure{"Cannot compare file contents."};
        if (content)
            *content = std::move(bytes);
        if (!base.mode)
            return tracked ? 'A' : '?';
        return git_oid_equal(&id, &base.id) &&
                       bool(st.st_mode & S_IXUSR) == (base.mode == GIT_FILEMODE_BLOB_EXECUTABLE)
                   ? 0
                   : 'M';
    }
};

void render(Project &project, Preview &out, const string &path, char change, const string &old,
            const string &next) {
    auto name = git_text::visible(path);
    out.text = "diff --git a/" + name + " b/" + name + "\n";
    out.text += "--- " + (change == 'A' || change == '?' ? "/dev/null" : "a/" + name) + "\n";
    out.text += "+++ " + (change == 'D' ? "/dev/null" : "b/" + name) + "\n";
    if (old == next) {
        out.notice = change == 'M' ? "Only the executable mode changed." : "Empty file.";
        return;
    }
    const int last = max(1, int(count(next.begin(), next.end(), '\n')) + !next.ends_with('\n'));
    size_t lines = 0, added = 0, removed = 0;
    bool leading = false;
    auto append = [&](const string &line) {
        project.check();
        if (++lines > 20000 || out.text.size() + line.size() + 1 > 2 * mib)
            throw Failure{"Patch exceeds the display limit."};
        out.text += line + "\n";
        if (line.starts_with("@@ ")) {
            // git_text emits a canonical header. Advance past all leading
            // context to the first real edit, including deletion-only hunks.
            int start = 0;
            auto marker = line.find(" +");
            if (marker == string::npos ||
                from_chars(line.data() + marker + 2, line.data() + line.size(), start).ec != errc{})
                throw Failure{"Invalid patch header."};
            if (out.hunks.size() >= 512)
                throw Failure{"Patch exceeds 512 hunks."};
            out.hunks.push_back({start, line, {}});
            leading = true;
        }
        if (out.hunks.empty())
            return;
        auto &h = out.hunks.back();
        h.text += line + "\n";
        if (leading && line.starts_with(' '))
            ++h.line;
        if (leading && (line.starts_with('+') || line.starts_with('-'))) {
            leading = false;
            h.line = clamp(h.line, 1, last);
            auto end = min<size_t>(line.size(), 120);
            while (end < line.size() && (line[end] & 0xc0) == 0x80)
                --end;
            h.summary += "  " + line.substr(0, end) + (end < line.size() ? "…" : "");
        }
    };
    if (!git_text::render(old, next, append, added, removed))
        out.notice = "Binary or non-UTF-8 content omitted.";
}
} // namespace

Changes changes(const string &root, const string &ref, GCancellable *cancel) {
    Changes out;
    try {
        Project project(cancel);
        project.open(root);
        project.baseline(ref);
        out.root = project.root;
        out.oid = project.oid;
        local::Fd dir{local::lookup(project.root)};
        project.directory(dir.fd, {});
        for (const auto &[path, base] : project.entries) {
            try {
                auto code = project.compare(path, base);
                if (!code)
                    continue;
                if (out.files.size() >= 6000)
                    throw Failure{"Comparison stopped after 6000 files.", true};
                out.files.push_back({path, code});
            } catch (const Skip &) {
                ++project.skipped;
            }
        }
        out.skipped = project.skipped;
    } catch (const Failure &e) {
        out.notice = e.message;
        out.capped = e.capped;
        if (!out.capped)
            out = {{}, {}, e.message, {}};
    } catch (const exception &) {
        return {{}, {}, "Cannot inspect the working tree.", {}};
    }
    return out;
}

Preview preview(const string &root, const string &ref, const string &path, GCancellable *cancel) {
    Preview out;
    try {
        Project project(cancel);
        project.open(root);
        if (!literal(path) || project.root.size() + path.size() >= 4095)
            throw Failure{"Choose a literal path inside the project."};
        project.baseline(ref, path);
        out.oid = project.oid;
        const auto &base = project.entry(path);
        string next;
        auto change = project.compare(path, base, &next);
        if (change == '!')
            throw Failure{"Resolve this conflict outside Temper."};
        if (!change)
            throw Failure{"No visible changes for this file."};
        render(project, out, path, change, project.original(base), next);
        if (!out.hunks.empty()) {
            g_autofree auto *digest = g_compute_checksum_for_data(
                G_CHECKSUM_SHA256, reinterpret_cast<const guchar *>(next.data()), next.size());
            out.work_hash = digest;
        }
    } catch (const Skip &e) {
        out.notice = e.message;
    } catch (const Failure &e) {
        out = {out.oid, {}, e.message, {}};
    } catch (const runtime_error &e) {
        out = {out.oid, {}, e.what(), {}};
    } catch (const exception &) {
        return {{}, {}, "Cannot preview this change.", {}};
    }
    return out;
}
} // namespace temper::vim_git
