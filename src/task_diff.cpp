#include "task_diff.hpp"
#include "git_text.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <dirent.h>
#include <git2.h>
#include <map>
#include <stdexcept>
#include <sys/stat.h>

namespace temper::task_diff {
namespace {
using namespace std;
namespace fs = std::filesystem;
constexpr size_t mib = 1024 * 1024, file_limit = 4 * mib, patch_limit = 2 * mib;
constexpr size_t max_paths = 20000;
constexpr auto exhausted = "Review truncated at the snapshot size or path limit.";
constexpr auto unstable = "The repository changed during capture. Refresh the review.";
constexpr auto special = "Skipped symlinks, special files, nested repositories or submodules.";

template <auto Free, class T> auto own(T *p) {
    return unique_ptr<T, decltype(Free)>(p, Free);
}

string hex_id(const git_oid &id) {
    char text[GIT_OID_MAX_HEXSIZE + 1]{};
    return git_oid_tostr(text, sizeof text, &id);
}

bool same_stat(const struct stat &a, const struct stat &b) {
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_mode == b.st_mode && a.st_size == b.st_size &&
           a.st_mtim.tv_sec == b.st_mtim.tv_sec && a.st_mtim.tv_nsec == b.st_mtim.tv_nsec &&
           a.st_ctim.tv_sec == b.st_ctim.tv_sec && a.st_ctim.tv_nsec == b.st_ctim.tv_nsec;
}

using git_text::visible;

enum Layer { Base, Head, Index, Work };
struct Version {
    unsigned mode = 0;
    git_oid id{};
    bool operator==(const Version &v) const { return mode == v.mode && git_oid_equal(&id, &v.id); }
};
struct File {
    array<Version, 4> versions{};
    string data;
    bool skip = false;
    unsigned flags = 0;
};

// Use raw trees, the actual index and regular file bytes only. Running Git
// status/diff would let drivers, filters or cached stat data affect evidence.
struct Review {
    Snapshot out;
    bool ready = git_libgit2_init() >= 0;
    git_repository *repo{};
    git_odb *odb{};
    git_index *index{};
    map<string, File> files;
    vector<pair<string, struct stat>> observed;
    size_t budget = 128 * mib, names = 0, visited = 0, tree_entries = 0, lines = 0;
    string index_path;
    struct stat index_stat{};
    bool has_index = false;

    ~Review() {
        if (ready) {
            git_index_free(index);
            git_odb_free(odb);
            git_repository_free(repo);
            git_libgit2_shutdown();
        }
    }

    void warn(const string &reason) {
        if (out.notice.find(reason) == string::npos) {
            if (!out.notice.empty())
                out.notice += " ";
            out.notice += reason;
        }
    }

    string head() const {
        git_oid oid{};
        if (git_reference_name_to_id(&oid, repo, "HEAD") < 0)
            throw runtime_error("No readable HEAD commit in this working tree.");
        return hex_id(oid);
    }

    bool fits(const git_oid &oid, git_object_t type) {
        size_t size = 0;
        git_object_t found{};
        if (git_odb_read_header(&size, &found, odb, &oid) || type != found)
            throw runtime_error("Required Git object is missing or invalid.");
        if (size > file_limit)
            return false;
        if (size > budget)
            throw runtime_error(exhausted);
        budget -= size;
        return true;
    }

    git_oid commit_tree(const string &text) {
        git_oid id{};
        if (text.size() != GIT_OID_MAX_HEXSIZE || git_oid_fromstrn(&id, text.c_str(), text.size()) ||
            !fits(id, GIT_OBJECT_COMMIT))
            throw runtime_error("A full, readable Git commit ID is required.");
        git_commit *commit = nullptr;
        if (git_commit_lookup(&commit, repo, &id))
            throw runtime_error("Cannot load the requested commit.");
        auto holder = own<git_commit_free>(commit);
        return *git_commit_tree_id(commit);
    }

    git_oid open_repository(const string &cwd) {
        if (!ready || cwd.size() > 4095 || !local::valid_path(cwd))
            throw runtime_error("A local absolute working directory is required.");
        error_code ec;
        auto dir = fs::canonical(cwd, ec);
        if (ec || !fs::is_directory(dir, ec) || git_repository_open_ext(&repo, dir.c_str(), 0, nullptr) ||
            git_repository_is_bare(repo) || !git_repository_workdir(repo) || git_repository_odb(&odb, repo))
            throw runtime_error("No readable local Git working tree.");
        auto root = fs::canonical(git_repository_workdir(repo), ec);
        auto relative = dir.lexically_relative(root);
        if (ec || root == root.root_path() || relative.empty() || *relative.begin() == ".." ||
            *relative.begin() == ".git" || !local::valid_path(root.string()))
            throw runtime_error("Cannot identify a safe Git working tree.");
        out.root = root.string();
        auto id = head();
        auto tree = commit_tree(id);
        out.head = out.base = id;
        return tree;
    }

    File &file(const string &name) {
        auto [it, inserted] = files.try_emplace(name);
        if (inserted)
            names += name.size();
        if (files.size() > max_paths || names > 8 * mib || name.size() > 4095)
            throw runtime_error(exhausted);
        if (name.empty() || name.front() == '/' || !local::valid_path("/" + name)) {
            it->second.skip = true;
            warn("Skipped unsafe or non-UTF-8 paths.");
        }
        return it->second;
    }

    void record(const string &path, Layer layer, unsigned mode, const git_oid &oid) {
        auto &entry = file(path);
        if (mode != GIT_FILEMODE_BLOB && mode != GIT_FILEMODE_BLOB_EXECUTABLE) {
            entry.skip = true;
            warn(special);
        }
        entry.versions[layer] = {mode, oid};
    }

    void tree(const git_oid &id, Layer layer, const string &prefix = {}, unsigned depth = 0) {
        if (depth > 64 || prefix.size() > 4095 || !fits(id, GIT_OBJECT_TREE))
            throw runtime_error(exhausted);
        git_tree *raw = nullptr;
        if (git_tree_lookup(&raw, repo, &id))
            throw runtime_error("Cannot read the commit tree.");
        auto owner = own<git_tree_free>(raw);
        auto count = git_tree_entrycount(raw);
        if ((tree_entries += count) > 2 * max_paths)
            throw runtime_error(exhausted);
        for (size_t i = 0; i < count; ++i) {
            auto *e = git_tree_entry_byindex(raw, i);
            string path = prefix + git_tree_entry_name(e);
            if (git_tree_entry_filemode(e) == GIT_FILEMODE_TREE)
                tree(*git_tree_entry_id(e), layer, path + "/", depth + 1);
            else
                record(path, layer, git_tree_entry_filemode(e), *git_tree_entry_id(e));
        }
    }

    void read_index() {
        git_buf path{};
        if (git_repository_item_path(&path, repo, GIT_REPOSITORY_ITEM_INDEX))
            throw runtime_error("Cannot locate the Git index.");
        index_path = path.ptr;
        git_buf_dispose(&path);
        has_index = !lstat(index_path.c_str(), &index_stat);
        if ((!has_index && errno != ENOENT) ||
            (has_index && (!S_ISREG(index_stat.st_mode) || index_stat.st_size > 16 * off_t(mib))) ||
            git_repository_index(&index, repo))
            throw runtime_error("Cannot safely read the Git index.");
        if (git_index_entrycount(index) > max_paths)
            throw runtime_error(exhausted);
        for (size_t i = 0; i < git_index_entrycount(index); ++i) {
            auto *e = git_index_get_byindex(index, i);
            auto &item = file(e->path);
            if (git_index_entry_stage(e)) {
                item.skip = true;
                warn("Skipped unresolved merge conflicts.");
            } else if (e->flags_extended & GIT_INDEX_ENTRY_EXTENDED_FLAGS) {
                item.skip = true;
                warn("Skipped sparse or intent-to-add entries.");
            } else {
                item.flags = e->flags & GIT_INDEX_ENTRY_VALID;
                record(e->path, Index, e->mode, e->id);
            }
        }
    }

    void read_file(const string &path, int pinned, const struct stat &st) {
        auto &item = file(path);
        if (item.skip)
            return;
        if (!S_ISREG(st.st_mode) || st.st_size < 0 || size_t(st.st_size) > file_limit) {
            item.skip = true;
            return warn(S_ISREG(st.st_mode) ? "Skipped files over 4 MiB." : special);
        }
        size_t length = st.st_size;
        if (length > budget)
            throw runtime_error(exhausted);
        budget -= length;
        local::Fd fd{open(("/proc/self/fd/" + to_string(pinned)).c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC)};
        if (fd.fd < 0)
            throw runtime_error("Cannot read a working file.");
        string bytes(length, '\0');
        for (size_t offset = 0; offset < length;) {
            auto n = read(fd.fd, bytes.data() + offset, length - offset);
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0)
                throw runtime_error(unstable);
            offset += n;
        }
        struct stat end{};
        if (fstat(fd.fd, &end) || !same_stat(st, end))
            throw runtime_error(unstable);
        observed.emplace_back(path, st);
        auto &work = item.versions[Work];
        work.mode = (st.st_mode & S_IXUSR) ? GIT_FILEMODE_BLOB_EXECUTABLE : GIT_FILEMODE_BLOB;
        if (git_odb_hash(&work.id, bytes.data(), bytes.size(), GIT_OBJECT_BLOB))
            throw runtime_error("Could not identify the working file contents.");
        if (work != item.versions[Index])
            item.data = std::move(bytes);
    }

    void directory(int pinned, const string &prefix, unsigned depth) {
        if (depth > 64 || prefix.size() > 4095 || (names += prefix.size()) > 8 * mib)
            throw runtime_error(exhausted);
        struct stat st{};
        if (fstat(pinned, &st))
            throw runtime_error(unstable);
        observed.emplace_back(prefix.empty() ? prefix : prefix.substr(0, prefix.size() - 1), st);
        if (depth && !fstatat(pinned, ".git", &st, AT_SYMLINK_NOFOLLOW))
            return warn(special);
        if (!fstatat(pinned, ".gitignore", &st, AT_SYMLINK_NOFOLLOW) &&
            (!S_ISREG(st.st_mode) || st.st_size > off_t(file_limit)))
            throw runtime_error("Cannot safely read Git ignore rules.");
        local::Fd dir{openat(pinned, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
        DIR *stream = dir.fd < 0 ? nullptr : fdopendir(dir.fd);
        if (!stream)
            throw runtime_error("Cannot read a working directory.");
        dir.fd = -1;
        unique_ptr<DIR, int (*)(DIR *)> owner(stream, closedir);
        for (;;) {
            errno = 0;
            auto *entry = readdir(stream);
            if (!entry) {
                if (errno)
                    throw runtime_error(unstable);
                return;
            }
            string name(entry->d_name);
            if (name == "." || name == ".." || name == ".git")
                continue;
            if (++visited > max_paths)
                throw runtime_error(exhausted);
            string path = prefix + name;
            local::Fd child{openat(pinned, name.c_str(), O_PATH | O_NOFOLLOW | O_CLOEXEC)};
            if (child.fd < 0 || fstat(child.fd, &st))
                throw runtime_error(unstable);
            bool folder = S_ISDIR(st.st_mode);
            if (auto it = files.find(path); it != files.end() && it->second.skip)
                continue;
            size_t pos = 0;
            bool tracked = folder ? !git_index_find_prefix(&pos, index, (path + "/").c_str())
                                  : git_index_get_bypath(index, path.c_str(), 0) != nullptr;
            if (!tracked) {
                int ignored = 0;
                if (git_ignore_path_is_ignored(&ignored, repo, path.c_str()))
                    throw runtime_error("Cannot evaluate Git ignore rules.");
                if (ignored)
                    continue;
            }
            if (folder)
                directory(child.fd, path + "/", depth + 1);
            else
                read_file(path, child.fd, st);
        }
    }

    string contents(const Version &version) {
        if (!version.mode)
            return {};
        if (!fits(version.id, GIT_OBJECT_BLOB))
            throw runtime_error("Review truncated at a Git blob over 4 MiB.");
        git_blob *blob = nullptr;
        if (git_blob_lookup(&blob, repo, &version.id))
            throw runtime_error("Cannot load a changed Git blob.");
        auto owner = own<git_blob_free>(blob);
        if (!git_blob_rawsize(blob))
            return {};
        return {static_cast<const char *>(git_blob_rawcontent(blob)), size_t(git_blob_rawsize(blob))};
    }

    void append(const string &line) {
        if (line.size() > 32768 || ++lines > 20000 || out.patch.size() + line.size() + 1 > patch_limit)
            throw runtime_error("Patch truncated at the display limit.");
        out.patch += line + "\n";
    }

    void delta(const string &name, const File &item, Layer layer) {
        const auto &a = item.versions[layer - 1], &b = item.versions[layer];
        if (a == b)
            return;
        string label = layer == Head    ? "Committed"
                       : layer == Index ? "Staged"
                       : a.mode         ? "Working tree"
                                        : "Untracked";
        string path = visible(name);
        append("[" + label + "] " + path);
        append("--- " + (a.mode ? "a/" + path : "/dev/null"));
        append("+++ " + (b.mode ? "b/" + path : "/dev/null"));
        if (a.mode != b.mode) {
            auto mode = [](unsigned bits) {
                return bits == GIT_FILEMODE_BLOB_EXECUTABLE ? "100755" : bits ? "100644" : "absent";
            };
            append(string("mode ") + mode(a.mode) + " -> " + mode(b.mode));
        }
        if (git_oid_equal(&a.id, &b.id))
            return;
        const string old = contents(a);
        string stored = layer == Work ? string{} : contents(b);
        const string &next = layer == Work ? item.data : stored;
        if (!git_text::render(
                old, next, [this](const string &line) { append(line); }, out.added, out.removed))
            warn("Binary or non-UTF-8 changes omitted.");
    }

    void verify() {
        // Catch changes to files read earlier, including directory additions
        // and replacements. Timestamps never contribute to the fingerprint.
        struct stat current{};
        for (const auto &[path, stamp] : observed) {
            auto full = path.empty() ? out.root : out.root + "/" + path;
            local::Fd fd{local::lookup(full)};
            if (fd.fd < 0 || fstat(fd.fd, &current) || !same_stat(stamp, current))
                throw runtime_error(unstable);
        }
        bool present = !lstat(index_path.c_str(), &current);
        if (present != has_index || (present ? !same_stat(index_stat, current) : errno != ENOENT) ||
            head() != out.head)
            throw runtime_error(unstable);
    }

    void capture(const string &cwd, const string &base) {
        auto tip = open_repository(cwd);
        auto start = tip;
        if (!base.empty()) {
            out.base.clear();
            start = commit_tree(base);
            out.base = local::fold(base);
        }
        tree(start, Base);
        if (git_oid_equal(&start, &tip)) {
            for (auto &[name, entry] : files)
                entry.versions[Head] = entry.versions[Base];
        } else
            tree(tip, Head);
        read_index();
        local::Fd root{local::lookup(out.root)};
        directory(root.fd, "", 0);
        auto checksum = own<g_checksum_free>(g_checksum_new(G_CHECKSUM_SHA256));
        auto field = [&](const string &value) {
            g_checksum_update(checksum.get(), reinterpret_cast<const guchar *>(value.c_str()),
                              value.size() + 1);
        };
        field(out.root);
        field(out.base);
        field(out.head);
        for (const auto &[path, item] : files) {
            if (item.skip)
                continue;
            field(path);
            field(to_string(item.flags));
            for (auto layer : {Index, Work}) {
                const auto &v = item.versions[layer];
                field(to_string(v.mode));
                field(hex_id(v.id));
            }
            if (item.versions[Base] == item.versions[Head] && item.versions[Head] == item.versions[Index] &&
                item.versions[Index] == item.versions[Work])
                continue;
            ++out.files;
            for (auto layer : {Head, Index, Work})
                delta(path, item, layer);
        }
        if (out.notice.empty()) {
            verify();
            out.fingerprint = g_checksum_get_string(checksum.get());
            out.complete = true;
        }
    }
};
} // namespace

Snapshot baseline(const std::string &cwd) {
    Review review;
    try {
        review.open_repository(cwd);
    } catch (const runtime_error &error) {
        review.warn(error.what());
    } catch (...) {
        review.warn("Cannot read the Git baseline.");
    }
    return std::move(review.out);
}

Snapshot inspect(const std::string &cwd, const std::string &base) {
    Review review;
    try {
        review.capture(cwd, base);
    } catch (const runtime_error &error) {
        review.warn(error.what());
    } catch (...) {
        review.warn("Cannot complete the Git review.");
    }
    return std::move(review.out);
}
} // namespace temper::task_diff
