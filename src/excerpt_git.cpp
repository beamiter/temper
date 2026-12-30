#include "excerpt_git.hpp"
#include "git_text.hpp"

#include <cerrno>
#include <optional>
#include <sys/stat.h>

namespace temper::excerpt {
namespace {
using namespace std;
namespace fs = filesystem;
constexpr size_t mib = 1024 * 1024;
constexpr auto changed = "The file, index or HEAD changed during review. Try again.";

template <auto Free, class T> auto own(T *raw) {
    return unique_ptr<T, decltype(Free)>(raw, Free);
}

bool regular(unsigned mode) {
    return mode == GIT_FILEMODE_BLOB || mode == GIT_FILEMODE_BLOB_EXECUTABLE;
}

struct File {
    local::Fd pinned;
    struct stat before{};

    File(const string &path, size_t limit, const char *message) : pinned{local::lookup(path)} {
        if (pinned.fd < 0 || fstat(pinned.fd, &before) || !S_ISREG(before.st_mode) || before.st_size < 0 ||
            size_t(before.st_size) > limit)
            throw runtime_error(message);
    }

    void verify(const string &path) const {
        local::Fd name{local::lookup(path)};
        struct stat now{};
        if (name.fd < 0 || fstat(name.fd, &now) || before.st_dev != now.st_dev ||
            before.st_ino != now.st_ino || before.st_size != now.st_size ||
            before.st_mtim.tv_sec != now.st_mtim.tv_sec || before.st_mtim.tv_nsec != now.st_mtim.tv_nsec ||
            before.st_ctim.tv_sec != now.st_ctim.tv_sec || before.st_ctim.tv_nsec != now.st_ctim.tv_nsec)
            throw runtime_error(changed);
    }

    // Unlike read() used by excerpts, preserve CRLF and let git_text escape
    // control bytes. Read one extra byte to detect growth or synthetic files.
    string bytes() const {
        local::Fd fd{
            open(("/proc/self/fd/" + to_string(pinned.fd)).c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC)};
        if (fd.fd < 0)
            throw runtime_error("Cannot open the working file.");
        string data(size_t(before.st_size) + 1, '\0');
        size_t pos = 0;
        while (pos < data.size()) {
            auto n = ::read(fd.fd, data.data() + pos, data.size() - pos);
            if (n < 0 && errno == EINTR)
                continue;
            if (n < 0)
                throw runtime_error("Cannot read the working file.");
            if (!n)
                break;
            pos += n;
        }
        if (pos != size_t(before.st_size))
            throw runtime_error(changed);
        data.resize(pos);
        return data;
    }
};

struct Repository {
    bool ready = git_libgit2_init() >= 0;
    git_repository *repo{};
    git_odb *db{};
    size_t budget = 64 * mib;
    ~Repository() {
        if (ready) {
            git_odb_free(db);
            git_repository_free(repo);
            git_libgit2_shutdown();
        }
    }

    void open(const fs::path &absolute, Comparison &out) {
        if (!ready || git_repository_open_ext(&repo, absolute.parent_path().c_str(), 0, nullptr) ||
            git_repository_is_bare(repo) || !git_repository_workdir(repo) || git_repository_odb(&db, repo))
            throw runtime_error("No readable local Git working tree for this file.");
        error_code ec;
        auto root = fs::canonical(git_repository_workdir(repo), ec);
        auto relative = absolute.lexically_relative(root);
        struct stat dotgit{};
        if (ec || root == root.root_path() || relative.empty() || *relative.begin() == ".." ||
            lstat((root / ".git").c_str(), &dotgit) ||
            !(S_ISDIR(dotgit.st_mode) || S_ISREG(dotgit.st_mode)) ||
            count(relative.native().begin(), relative.native().end(), '/') >= 64)
            throw runtime_error("Cannot identify a safe repository-relative file path.");
        out.root = root;
        out.path = relative;
    }

    git_oid head() const {
        git_oid id{};
        if (git_reference_name_to_id(&id, repo, "HEAD"))
            throw runtime_error("No readable HEAD commit in this working tree.");
        return id;
    }

    string index_path() const {
        git_buf path{};
        if (git_repository_item_path(&path, repo, GIT_REPOSITORY_ITEM_INDEX))
            throw runtime_error("Cannot locate the Git index.");
        string name(path.ptr);
        git_buf_dispose(&path);
        return name;
    }

    void tracked(const string &path) const {
        git_index *index = nullptr;
        if (git_repository_index(&index, repo))
            throw runtime_error("Cannot read the Git index.");
        auto owner = own<git_index_free>(index);
        auto *e = git_index_get_bypath(index, path.c_str(), 0);
        if (!e || e->path != path)
            throw runtime_error("This path is untracked, staged for deletion or in conflict.");
        if (!regular(e->mode) || (e->flags_extended & GIT_INDEX_ENTRY_EXTENDED_FLAGS))
            throw runtime_error("Select a regular tracked file without sparse or intent-to-add flags.");
    }

    void reserve(const git_oid &id, git_object_t type, size_t limit) {
        size_t size{};
        git_object_t actual{};
        if (git_odb_read_header(&size, &actual, db, &id) || type != actual)
            throw runtime_error("A required Git object is unavailable.");
        if (size > limit || size > budget)
            throw runtime_error(type == GIT_OBJECT_BLOB
                                    ? "The HEAD file exceeds 1 MiB."
                                    : "The Git commit or directory exceeds the review limits.");
        budget -= size;
    }

    // Resolve one literal path component at a time. No pathspec expansion or
    // symlink traversal. An absent HEAD path with a regular index entry is new.
    optional<string> original(const git_oid &id, const fs::path &path) {
        reserve(id, GIT_OBJECT_COMMIT, mib);
        git_commit *commit = nullptr;
        if (git_commit_lookup(&commit, repo, &id))
            throw runtime_error("Cannot read the HEAD commit.");
        auto holder = own<git_commit_free>(commit);
        auto node = *git_commit_tree_id(commit);
        auto mode = GIT_FILEMODE_TREE;
        for (const auto &part : path) {
            if (mode != GIT_FILEMODE_TREE)
                throw runtime_error("The HEAD path crosses a non-directory.");
            reserve(node, GIT_OBJECT_TREE, 4 * mib);
            git_tree *tree = nullptr;
            if (git_tree_lookup(&tree, repo, &node))
                throw runtime_error("Cannot read the HEAD tree.");
            auto owner = own<git_tree_free>(tree);
            auto *entry = git_tree_entry_byname(tree, part.c_str());
            if (!entry)
                return nullopt;
            mode = git_tree_entry_filemode(entry);
            node = *git_tree_entry_id(entry);
        }
        if (!regular(mode))
            throw runtime_error("This path is not a regular file in HEAD.");
        reserve(node, GIT_OBJECT_BLOB, mib);
        git_blob *blob = nullptr;
        if (git_blob_lookup(&blob, repo, &node))
            throw runtime_error("Cannot read the HEAD file.");
        auto owner = own<git_blob_free>(blob);
        auto size = size_t(git_blob_rawsize(blob));
        return size ? string(static_cast<const char *>(git_blob_rawcontent(blob)), size) : string{};
    }
};

void diff(Comparison &result, const optional<string> &old, const string &next) {
    auto &out = result.detail;
    if (old && *old == next) {
        out.notice = "The file matches HEAD.";
        return;
    }
    out.files = 1;
    size_t lines = 0;
    auto append = [&](const string &line) {
        if (line.size() > 32768 || ++lines > 20000 || out.text.size() + line.size() + 1 > 2 * mib)
            throw runtime_error("Preview truncated at the display limit.");
        out.text += line + "\n";
    };
    auto name = git_text::visible(result.path);
    try {
        append("diff --git a/" + name + " b/" + name);
        append(old ? "--- a/" + name : "--- /dev/null");
        append("+++ b/" + name);
        const string empty;
        if (!git_text::render(old ? *old : empty, next, append, out.added, out.removed))
            out.notice = "Binary or non-UTF-8 content omitted.";
    } catch (const runtime_error &e) {
        out.notice = e.what();
    }
}
} // namespace

Comparison compare(const string &absolute, bool blame) {
    if (absolute.size() > 4095 || !local::valid_path(absolute) || absolute.ends_with('/') ||
        absolute.find("//") != string::npos)
        throw runtime_error("Choose an absolute local file path without unsafe characters.");
    for (const auto &part : fs::path(absolute))
        if (part == "." || part == ".git")
            throw runtime_error("Choose a file outside Git metadata using its exact path.");
    File work(absolute, mib, "Choose a regular file up to 1 MiB without symbolic links.");
    Repository repo;
    Comparison result;
    repo.open(absolute, result);
    auto head = repo.head();
    char hex[GIT_OID_MAX_HEXSIZE + 1]{};
    result.head = git_oid_tostr(hex, sizeof hex, &head);
    auto name = repo.index_path();
    File index(name, 16 * mib, "Cannot safely read the Git index (16 MiB limit).");
    repo.tracked(result.path);
    auto old = repo.original(head, result.path);
    if (blame) {
        if (!old)
            throw runtime_error("A newly staged file has no HEAD lines to annotate.");
        result.detail = git_history::blame(result.root, result.head, result.path);
    } else {
        diff(result, old, work.bytes());
    }
    work.verify(absolute);
    index.verify(name);
    auto current = repo.head();
    if (!git_oid_equal(&head, &current))
        throw runtime_error(changed);
    return result;
}
} // namespace temper::excerpt
