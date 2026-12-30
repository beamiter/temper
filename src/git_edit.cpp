#include "git_edit.hpp"
#include "file_access.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <stdexcept>
#include <sys/stat.h>

namespace temper::git_view {
namespace {
using namespace std;
using local::Fd;
namespace fs = std::filesystem;
using Index = unique_ptr<git_index, decltype(&git_index_free)>;
constexpr auto stale = "Git or the file changed after preview. Refresh and review the change again.";
constexpr auto unsupported = "This index entry requires a Git client. Preview only.";
constexpr auto filtered = "This path uses Git content conversion. Stage it in a Git client.";
constexpr auto unavailable = "Cannot access the Git index safely. Check the repository and permissions.";

void require(bool ok, const char *message = stale) {
    if (!ok)
        throw runtime_error(message);
}

// The viewer discovers a local working tree by path. Never write its default
// index when Git commands in this process could target another repository,
// index, namespace or object store.
void check_environment() {
    for (const char *key :
         {"GIT_INDEX_FILE", "GIT_DIR", "GIT_COMMON_DIR", "GIT_WORK_TREE", "GIT_OBJECT_DIRECTORY",
          "GIT_ALTERNATE_OBJECT_DIRECTORIES", "GIT_NAMESPACE", "GIT_QUARANTINE_PATH"})
        if (g_getenv(key))
            throw runtime_error(string(key) + " is set. Git changes are read-only.");
}

string oid(const git_oid *id) {
    if (!id || git_oid_is_zero(id))
        return {};
    char text[GIT_OID_HEXSZ + 1]{};
    return git_oid_tostr(text, sizeof text, id);
}

struct Buffer {
    git_buf value = GIT_BUF_INIT;
    ~Buffer() { git_buf_dispose(&value); }
};

// Never approximate a custom clean filter by staging the raw disk bytes.
// Standard libgit2 normalization is allowed only when it leaves the data intact.
void check_filters(git_repository *repo, const string &path, const string &data) {
    for (auto *key : {"filter", "working-tree-encoding", "ident"}) {
        const char *value = nullptr;
        require(!git_attr_get(&value, repo, 0, path.c_str(), key) &&
                    (GIT_ATTR_IS_UNSPECIFIED(value) || GIT_ATTR_IS_FALSE(value)),
                filtered);
    }
    git_filter_list *raw = nullptr;
    require(!git_filter_list_load(&raw, repo, nullptr, path.c_str(), GIT_FILTER_TO_ODB, 0), filtered);
    unique_ptr<git_filter_list, decltype(&git_filter_list_free)> filters(raw, git_filter_list_free);
    if (filters) {
        Buffer output;
        require(!git_filter_list_apply_to_buffer(&output.value, raw, data.data(), data.size()) &&
                    output.value.size == data.size() &&
                    (data.empty() || !memcmp(output.value.ptr, data.data(), data.size())),
                filtered);
    }
}

bool regular(unsigned mode) {
    return mode == GIT_FILEMODE_BLOB || mode == GIT_FILEMODE_BLOB_EXECUTABLE;
}

void describe(Edit &edit, git_repository *repo, const git_diff_delta &delta) {
    check_environment();
    const auto &file = edit.file;
    bool unstage = file.area == Area::staged;
    require(file.change == 'A' || file.change == '?' || file.change == 'D' || file.change == 'M',
            unsupported);
    edit.old_mode = delta.old_file.mode;
    edit.new_mode = delta.new_file.mode;
    if (file.change != 'A' && file.change != '?')
        require(regular(edit.old_mode), unsupported);
    if (file.change != 'D')
        require(regular(edit.new_mode), unsupported);
    if (file.change == 'M')
        require(edit.old_mode == edit.new_mode && !edit.hunks.empty(),
                "File mode changes require a Git client. Preview only.");
    git_oid commit{};
    if (git_reference_name_to_id(&commit, repo, "HEAD") == 0)
        edit.commit = oid(&commit);
    else
        require(git_repository_head_unborn(repo) == 1, unavailable);

    git_index *raw = nullptr;
    require(!git_repository_index(&raw, repo), unavailable);
    Index index(raw, git_index_free);
    require(git_index_path(raw) && !git_index_has_conflicts(raw),
            "Resolve index conflicts in Git first. Preview only.");
    edit.index = git_index_path(raw);
    edit.index_id = oid(git_index_checksum(raw));
    require(local::valid_path(edit.index) && fs::path(edit.index).filename() == "index", unavailable);
    Fd dir{local::lookup(fs::path(edit.index).parent_path())};
    struct stat st{};
    require(dir.fd >= 0 && !fstat(dir.fd, &st) && S_ISDIR(st.st_mode), unavailable);
    edit.device = st.st_dev;
    edit.inode = st.st_ino;
    if (!fstatat(dir.fd, "index", &st, AT_SYMLINK_NOFOLLOW))
        require(S_ISREG(st.st_mode) && st.st_nlink == 1 && st.st_size <= 32 * 1024 * 1024, unavailable);
    else
        require(errno == ENOENT && edit.index_id.empty(), unavailable);
    auto *entry = git_index_get_bypath(raw, file.path.c_str(), 0);
    if ((!unstage && file.area == Area::untracked) || (unstage && file.change == 'D'))
        require(!entry);
    else {
        const auto &side = unstage ? delta.new_file : delta.old_file;
        require(entry && entry->mode == side.mode && git_oid_equal(&entry->id, &side.id) &&
                file.path == entry->path);
        require(!(entry->flags_extended & GIT_INDEX_ENTRY_EXTENDED_FLAGS) &&
                    !(entry->flags & GIT_INDEX_ENTRY_VALID),
                unsupported);
    }
    if (!unstage && file.change != 'D')
        check_filters(repo, file.path, edit.after);
}

// Git hunk line numbers are one-based except an empty range, whose start
// denotes the preceding line. Preserve CRLF and the lack of a final newline.
pair<size_t, size_t> offsets(const string &s, Edit::Range range) {
    int first = range.start - (range.lines ? 1 : 0);
    require(first >= 0 && range.lines >= 0);
    size_t offset = 0;
    auto skip = [&](int lines) {
        for (int i = 0; i < lines; ++i) {
            require(offset < s.size());
            size_t end = s.find('\n', offset);
            offset = end == string::npos ? s.size() : end + 1;
        }
    };
    skip(first);
    auto start = offset;
    skip(range.lines);
    return {start, offset - start};
}

string edited(const Edit &edit, optional<size_t> hunk) {
    bool reverse = edit.file.area == Area::staged;
    const auto &from = reverse ? edit.after : edit.before;
    const auto &to = reverse ? edit.before : edit.after;
    if (!hunk)
        return to;
    require(edit.file.change == 'M' && *hunk < edit.hunks.size(), "Select a complete, modified hunk.");
    auto [old_lines, new_lines] = edit.hunks[*hunk];
    if (reverse)
        swap(old_lines, new_lines);
    auto [pos, count] = offsets(from, old_lines);
    auto [start, length] = offsets(to, new_lines);
    string result = from;
    result.replace(pos, count, to, start, length);
    require(result != from && result.size() <= 1024 * 1024,
            "The selected change cannot be applied on its own.");
    return result;
}

void write_all(int fd, string_view bytes) {
    while (!bytes.empty()) {
        auto n = write(fd, bytes.data(), bytes.size());
        if (n < 0 && errno == EINTR)
            continue;
        require(n > 0, "Could not write the Git index. Check free space.");
        bytes.remove_prefix(n);
    }
}

string read_index(int dir, const char *name, mode_t *mode = nullptr) {
    Fd fd{openat(dir, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC)};
    if (fd.fd < 0 && errno == ENOENT && mode)
        return {};
    struct stat st{};
    require(fd.fd >= 0 && !fstat(fd.fd, &st) && S_ISREG(st.st_mode) && st.st_nlink == 1 && st.st_size > 0 &&
                st.st_size <= 32 * 1024 * 1024,
            unavailable);
    if (mode)
        *mode = st.st_mode & 0777;
    string result(st.st_size, '\0');
    for (size_t pos = 0; pos < result.size();) {
        auto n = read(fd.fd, result.data() + pos, result.size() - pos);
        if (n < 0 && errno == EINTR)
            continue;
        require(n > 0, unavailable);
        pos += n;
    }
    struct stat end{};
    require(!fstat(fd.fd, &end) && end.st_size == st.st_size && end.st_ctim.tv_sec == st.st_ctim.tv_sec &&
            end.st_ctim.tv_nsec == st.st_ctim.tv_nsec);
    return result;
}

// Keep Git's real index.lock from the first revalidation until publication.
// libgit2 writes a private copy, so its internal lock never conflicts with
// ours. The working tree is never opened for writing.
struct Transaction {
    Fd dir{-1}, lock{-1};
    mode_t mode = 0600;
    bool published = false;
    string scratch, original, prepared;

    bool owns_lock() const {
        struct stat a{}, b{};
        return lock.fd >= 0 && !fstat(lock.fd, &a) &&
               !fstatat(dir.fd, "index.lock", &b, AT_SYMLINK_NOFOLLOW) && a.st_dev == b.st_dev &&
               a.st_ino == b.st_ino && a.st_nlink == 1;
    }

    ~Transaction() {
        if (!scratch.empty()) {
            unlink((scratch + "/index.lock").c_str());
            unlink((scratch + "/index").c_str());
            rmdir(scratch.c_str());
        }
        if (!published && owns_lock())
            unlinkat(dir.fd, "index.lock", 0);
    }

    void start(const Edit &edit) {
        dir.fd = local::lookup(fs::path(edit.index).parent_path());
        struct stat st{};
        require(dir.fd >= 0 && !fstat(dir.fd, &st) && st.st_dev == edit.device && st.st_ino == edit.inode);
        lock.fd = openat(dir.fd, "index.lock", O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (lock.fd < 0)
            throw runtime_error(errno == EEXIST ? "The Git index is locked. Wait for Git and refresh."
                                                : unavailable);
        original = read_index(dir.fd, "index", &mode);
        auto tmp = "/proc/self/fd/" + to_string(dir.fd) + "/temper-index-XXXXXX";
        require(mkdtemp(tmp.data()), unavailable);
        scratch = std::move(tmp);
        if (!original.empty()) {
            Fd tmpfile{open((scratch + "/index").c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600)};
            require(tmpfile.fd >= 0, unavailable);
            write_all(tmpfile.fd, original);
        }
    }

    void prepare(const Edit &edit, git_repository *repo, const string &data) {
        git_index *raw = nullptr;
        require(!git_index_open(&raw, (scratch + "/index").c_str()), unavailable);
        Index index(raw, git_index_free);
        require(oid(git_index_checksum(raw)) == edit.index_id);
        const auto &file = edit.file;
        bool reverse = file.area == Area::staged;
        if (reverse ? file.change == 'A' : file.change == 'D') {
            require(!git_index_remove(raw, file.path.c_str(), 0));
        } else {
            if (!reverse)
                check_filters(repo, file.path, data);
            git_index_entry entry{};
            entry.path = file.path.c_str();
            entry.mode = reverse ? edit.old_mode : edit.new_mode;
            require(!git_blob_create_from_buffer(&entry.id, repo, data.data(), data.size()),
                    "Cannot write a Git blob. Check the object database.");
            // Leave the cached stat fields zeroed. Even a successful hunk
            // operation normally leaves the disk file different from the index.
            auto expected = git_index_entrycount(raw) + (git_index_get_bypath(raw, entry.path, 0) ? 0 : 1);
            require(!git_index_add(raw, &entry) && git_index_entrycount(raw) == expected, unsupported);
        }
        require(!git_index_write(raw), "Could not prepare the updated index.");
        Fd tmpdir{open(scratch.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)};
        require(tmpdir.fd >= 0, unavailable);
        prepared = read_index(tmpdir.fd, "index");
        write_all(lock.fd, prepared);
        require(!fchmod(lock.fd, mode) && !fsync(lock.fd), "Cannot flush the Git index.");
    }

    void publish() {
        mode_t current = 0600;
        require(read_index(dir.fd, "index", &current) == original && mode == current && owns_lock());
        // Checking ownership alone cannot detect an in-place edit to our lock.
        require(read_index(dir.fd, "index.lock", &current) == prepared && mode == current && owns_lock(),
                "The Git index lock changed. Refresh and review the change again.");
        check_environment();
        require(!renameat(dir.fd, "index.lock", dir.fd, "index"), "Could not replace the Git index.");
        published = true;
    }
};

void verify(const Edit &edit) {
    auto fresh = preview(edit.root, edit.head, edit.file);
    require(fresh.edit && *fresh.edit == edit);
}

struct Runtime {
    Runtime() { require(git_libgit2_init() >= 0, unavailable); }
    ~Runtime() { git_libgit2_shutdown(); }
};
} // namespace

void prepare_edit(Preview &out, git_repository *repo, const git_diff_delta &delta, Edit edit) {
    try {
        describe(edit, repo, delta);
        out.edit = std::make_shared<Edit>(std::move(edit));
        if (out.hunks.empty())
            out.notice = "Empty file. Only whole-file changes are available.";
    } catch (const std::runtime_error &e) {
        out.notice = e.what();
    }
}

std::string apply(const std::shared_ptr<const Edit> &edit, std::optional<size_t> hunk) {
    try {
        require(bool(edit), "Select a change to review first.");
        check_environment();
        Runtime runtime;
        auto data = edited(*edit, hunk);
        Transaction update;
        update.start(*edit);
        verify(*edit);
        git_repository *raw = nullptr;
        require(!git_repository_open_ext(&raw, edit->root.c_str(), GIT_REPOSITORY_OPEN_NO_SEARCH, nullptr));
        std::unique_ptr<git_repository, decltype(&git_repository_free)> repo(raw, git_repository_free);
        require(git_repository_workdir(raw) && edit->root == git_repository_workdir(raw));
        update.prepare(*edit, raw, data);
        verify(*edit);
        update.publish();
        return {};
    } catch (const std::exception &e) {
        return e.what();
    }
}
} // namespace temper::git_view
