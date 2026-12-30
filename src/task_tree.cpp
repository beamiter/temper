#include "task_tree.hpp"
#include "file_access.hpp"

#include <algorithm>
#include <cerrno>
#include <git2.h>
#include <optional>
#include <stdexcept>
#include <sys/stat.h>
#include <tuple>

namespace temper::task_tree {
using namespace std;
namespace fs = std::filesystem;

struct Identity {
    // Keeping an O_PATH descriptor prevents inode reuse after a directory is removed.
    struct Directory {
        string path;
        shared_ptr<local::Fd> pin;

        bool operator==(const Directory &other) const {
            struct stat a{}, b{};
            return path == other.path && !fstat(pin->fd, &a) && !fstat(other.pin->fd, &b) &&
                   a.st_dev == b.st_dev && a.st_ino == b.st_ino;
        }
    };
    struct Location {
        Directory root, admin, common, cwd;
        string head;
        bool operator==(const Location &) const = default;
    };
    Location source;
    string base, name, path;
    optional<Location> task;
    bool recovered = false;
};

namespace {
constexpr auto stale = "The repository or task directory changed. Review the task again.";
constexpr auto storage = "Choose a private state directory outside Git repositories, without symbolic links.";
constexpr auto occupied = "A task path, branch or worktree already exists. Review a new plan.";
constexpr auto unavailable = "Choose a local Git working directory with a committed HEAD.";
constexpr auto unsafe = "The Git metadata is not safe for creating a task worktree.";

void require(bool ok, const char *message = stale) {
    if (!ok)
        throw runtime_error(message);
}

struct Runtime {
    Runtime() {
        for (auto *key : {"GIT_DIR", "GIT_WORK_TREE", "GIT_COMMON_DIR", "GIT_INDEX_FILE",
                          "GIT_OBJECT_DIRECTORY", "GIT_ALTERNATE_OBJECT_DIRECTORIES", "GIT_NAMESPACE",
                          "GIT_QUARANTINE_PATH", "GIT_CONFIG_COUNT", "GIT_CONFIG_PARAMETERS"})
            if (g_getenv(key))
                throw runtime_error(string(key) + " is set. Cannot isolate a Git task.");
        require(git_libgit2_init() >= 0, unavailable);
    }
    ~Runtime() { git_libgit2_shutdown(); }
};

string clean(const string &path) {
    require(local::valid_path(path), "Use an absolute directory without control characters or '..'.");
    auto result = fs::path(path).lexically_normal();
    if (!result.has_filename())
        result = result.parent_path();
    return result;
}

Identity::Directory directory(const string &path) {
    auto fd = make_shared<local::Fd>(local::lookup(clean(path)));
    struct stat st{};
    require(fd->fd >= 0 && !fstat(fd->fd, &st) && S_ISDIR(st.st_mode) &&
                !faccessat(fd->fd, ".", X_OK, AT_EACCESS),
            "Task directories must exist and be accessible without symbolic links.");
    return {clean(path), std::move(fd)};
}

bool absent(int parent, const char *name) {
    struct stat st{};
    return fstatat(parent, name, &st, AT_SYMLINK_NOFOLLOW) && errno == ENOENT;
}

string state() {
    const char *dir = g_getenv("XDG_STATE_HOME");
    if (!dir || !*dir)
        dir = g_get_user_state_dir();
    return clean(dir) + "/temper/worktrees";
}

// Walk from / rather than following an XDG path through a symlink. The last
// directory belongs exclusively to this user. Never nest a checkout in a repo.
local::Fd storage_directory(bool create) {
    fs::path parent = state();
    local::Fd dir{open("/", O_PATH | O_DIRECTORY | O_CLOEXEC)};
    bool private_parent = false;
    for (const auto &part : parent) {
        if (part != "/") {
            int next = openat(dir.fd, part.c_str(), O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (next < 0 && errno == ENOENT) {
                if (!create)
                    return {-1};
                require(!mkdirat(dir.fd, part.c_str(), 0700) || errno == EEXIST, storage);
                next = openat(dir.fd, part.c_str(), O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            }
            require(next >= 0, storage);
            close(dir.fd);
            dir.fd = next;
        }
        struct stat st{};
        require(!fstat(dir.fd, &st) && (st.st_uid == getuid() || st.st_uid == 0) &&
                    (private_parent || !(st.st_mode & 0022) || (st.st_uid == 0 && (st.st_mode & S_ISVTX))) &&
                    absent(dir.fd, ".git") &&
                    (absent(dir.fd, "HEAD") || absent(dir.fd, "objects") || absent(dir.fd, "refs")),
                storage);
        private_parent |= st.st_uid == getuid() && !(st.st_mode & 0077);
    }
    struct stat st{};
    require(!fstat(dir.fd, &st) && st.st_uid == getuid() && !(st.st_mode & 0077), storage);
    return {exchange(dir.fd, -1)};
}

// Keep the baseline outside the checkout. No command, title or task output
// belongs here. A partial file is never accepted as a review baseline.
void save_base(int parent, const Identity &id) {
    constexpr auto error = "Worktree created, but its review baseline could not be saved.";
    auto file = id.name + ".base";
    local::Fd fd{openat(parent, file.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600)};
    require(fd.fd >= 0 && !fchmod(fd.fd, 0600) &&
                write(fd.fd, id.base.data(), id.base.size()) == GIT_OID_HEXSZ && !fsync(fd.fd),
            error);
}

struct Baseline {
    string hash;
    timespec saved;
};

optional<Baseline> read_base(int parent, const string &name) {
    auto file = name + ".base";
    struct stat before{}, st{};
    if (fstatat(parent, file.c_str(), &before, AT_SYMLINK_NOFOLLOW) || !S_ISREG(before.st_mode))
        return {};
    local::Fd fd{openat(parent, file.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)};
    if (fd.fd < 0 || fstat(fd.fd, &st) || st.st_ino != before.st_ino || st.st_dev != before.st_dev ||
        st.st_uid != getuid() || st.st_nlink != 1 || (st.st_mode & 0777) != 0600 ||
        st.st_size != GIT_OID_HEXSZ)
        return {};
    char bytes[GIT_OID_HEXSZ + 1]{};
    if (read(fd.fd, bytes, sizeof bytes) != GIT_OID_HEXSZ)
        return {};
    string hash(bytes, GIT_OID_HEXSZ);
    if (hash.find_first_not_of("0123456789abcdef") != string::npos)
        return {};
    return Baseline{hash, st.st_mtim};
}

// These are the only existing directory chains libgit2 should write through.
// Reject symlinks, special files and world-writable Git metadata. A group
// write bit is common in user repositories initialized with umask 0002.
void check_targets(const Identity &id, int parent) {
    for (auto sub : {"refs/heads/temper", "logs/refs/heads/temper", "worktrees"}) {
        int base = id.source.common.pin->fd;
        local::Fd dir{-1};
        for (const auto &part : fs::path(sub)) {
            int next = openat(base, part.c_str(), O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (next < 0 && errno == ENOENT)
                break;
            struct stat st{};
            if (dir.fd >= 0)
                close(dir.fd);
            dir.fd = next;
            require(next >= 0 && !fstat(next, &st) && st.st_uid == getuid() && !(st.st_mode & 0002), unsafe);
            base = next;
        }
        require(absent(id.source.common.pin->fd, (string(sub) + "/" + id.name).c_str()), occupied);
    }
    require(parent < 0 || (absent(parent, id.name.c_str()) && absent(parent, (id.name + ".base").c_str())),
            occupied);
}

using Repository = unique_ptr<git_repository, decltype(&git_repository_free)>;
struct Checkout {
    Repository repo;
    Identity::Location location;
    string commit;
};

Checkout inspect(const string &path) {
    auto cwd = directory(path);
    git_repository *raw = nullptr;
    require(!git_repository_open_ext(&raw, cwd.path.c_str(), 0, nullptr), unavailable);
    Repository repo(raw, git_repository_free);
    require(!git_repository_is_bare(raw) && git_repository_workdir(raw) && git_repository_path(raw) &&
                git_repository_commondir(raw),
            unavailable);
    auto root = clean(git_repository_workdir(raw)) == cwd.path ? cwd : directory(git_repository_workdir(raw));
    auto admin = directory(git_repository_path(raw));
    auto common =
        clean(git_repository_commondir(raw)) == admin.path ? admin : directory(git_repository_commondir(raw));
    require(root.path != "/" && (cwd.path == root.path || cwd.path.starts_with(root.path + "/")), unsafe);
    struct stat st{};
    require(!fstat(common.pin->fd, &st) && st.st_uid == getuid() && !(st.st_mode & 0002), unsafe);
    require(!fstatat(admin.pin->fd, "HEAD", &st, AT_SYMLINK_NOFOLLOW) && S_ISREG(st.st_mode), unsafe);
    require(!fstatat(root.pin->fd, ".git", &st, AT_SYMLINK_NOFOLLOW), unsafe);
    if (git_repository_is_worktree(raw)) {
        require(S_ISREG(st.st_mode) && st.st_nlink == 1, unsafe);
        for (auto name : {"commondir", "gitdir"})
            require(!fstatat(admin.pin->fd, name, &st, AT_SYMLINK_NOFOLLOW) && S_ISREG(st.st_mode), unsafe);
        git_worktree *linked = nullptr;
        require(!git_worktree_open_from_repository(&linked, raw), unsafe);
        unique_ptr<git_worktree, decltype(&git_worktree_free)> tree(linked, git_worktree_free);
        require(!git_worktree_validate(linked) && git_worktree_path(linked) &&
                    clean(git_worktree_path(linked)) == root.path &&
                    admin.path == common.path + "/worktrees/" + git_worktree_name(linked),
                unsafe);
    } else
        require(S_ISDIR(st.st_mode) && admin.path == root.path + "/.git" && admin == common, unsafe);

    git_reference *head = nullptr;
    require(!git_repository_head(&head, raw), unavailable);
    unique_ptr<git_reference, decltype(&git_reference_free)> ref(head, git_reference_free);
    const auto *target = git_reference_target(head);
    require(target && git_reference_name(head), unavailable);
    char oid[GIT_OID_HEXSZ + 1]{};
    git_oid_tostr(oid, sizeof oid, target);
    return {std::move(repo), {root, admin, common, cwd, git_reference_name(head)}, oid};
}

void verify(const Plan &p) {
    require(bool(p.identity));
    const auto &id = *p.identity;
    require(p.root == id.source.root.path && p.base == id.base && p.branch == "temper/" + id.name &&
            p.path == id.path && id.path == state() + "/" + id.name &&
            p.cwd == id.path + id.source.cwd.path.substr(p.root.size()));
}

Checkout source(const Plan &p) {
    verify(p);
    auto current = inspect(p.identity->source.cwd.path);
    require(current.location == p.identity->source && current.commit == p.base,
            "The source repository or HEAD changed. Review the task again.");
    return current;
}

using Commit = unique_ptr<git_commit, decltype(&git_commit_free)>;
Commit commit_at(git_repository *repo, const string &hash) {
    git_oid oid{};
    git_commit *raw = nullptr;
    require(!git_oid_fromstr(&oid, hash.c_str()) && !git_commit_lookup(&raw, repo, &oid), unavailable);
    return {raw, git_commit_free};
}

Identity::Location task(const Plan &p, bool start) {
    verify(p);
    auto &id = *p.identity;
    auto parent = storage_directory(false);
    require(parent.fd >= 0 && !(id.recovered && start));
    if (id.recovered) {
        auto saved = read_base(parent.fd, id.name);
        require(saved && saved->hash == id.base, "The saved task baseline changed.");
    }
    auto current = inspect(p.cwd);
    const auto &loc = current.location;
    require(loc.root.path == p.path && loc.common == id.source.common &&
            loc.admin.path == loc.common.path + "/worktrees/" + id.name &&
            loc.head == "refs/heads/" + p.branch && (!id.task || loc == *id.task));
    require(!start || current.commit == p.base, "The task branch moved before the task started.");
    commit_at(current.repo.get(), current.commit);
    if (id.recovered && p.base != current.commit)
        commit_at(current.repo.get(), p.base);
    return loc;
}
} // namespace

Plan plan(const std::string &cwd) {
    Runtime runtime;
    auto current = inspect(cwd);
    auto &loc = current.location;
    auto commit = commit_at(current.repo.get(), current.commit);
    auto suffix = loc.cwd.path.substr(loc.root.path.size());
    if (!suffix.empty()) {
        git_tree *tree = nullptr;
        require(!git_commit_tree(&tree, commit.get()), unavailable);
        unique_ptr<git_tree, decltype(&git_tree_free)> owner(tree, git_tree_free);
        git_tree_entry *entry = nullptr;
        require(!git_tree_entry_bypath(&entry, tree, suffix.c_str() + 1),
                "The working directory must exist in the HEAD commit.");
        unique_ptr<git_tree_entry, decltype(&git_tree_entry_free)> item(entry, git_tree_entry_free);
        require(git_tree_entry_filemode(entry) == GIT_FILEMODE_TREE,
                "The working directory must be a regular directory in HEAD.");
    }
    g_autofree char *uuid = g_uuid_string_random();
    auto name = string("task-") + uuid;
    auto path = state() + "/" + name;
    auto id = make_shared<Identity>(Identity{loc, current.commit, name, path, {}});
    auto parent = storage_directory(false);
    check_targets(*id, parent.fd);
    return {loc.root.path, current.commit, "temper/" + name, path, path + suffix, id};
}

std::vector<Plan> retained(const std::string &cwd) {
    Runtime runtime;
    auto current = inspect(cwd);
    auto parent = storage_directory(false);
    if (parent.fd < 0)
        return {};
    struct List {
        git_strarray names{};
        ~List() { git_strarray_dispose(&names); }
    } trees;
    require(!git_worktree_list(&trees.names, current.repo.get()), "Cannot list repository worktrees.");
    vector<pair<string, Baseline>> candidates;
    for (size_t i = 0; i < trees.names.count; ++i) {
        string name = trees.names.strings[i];
        if (name.size() != 41 || !name.starts_with("task-") || !g_uuid_string_is_valid(name.c_str() + 5))
            continue;
        if (auto base = read_base(parent.fd, name))
            candidates.emplace_back(name, *base);
    }
    ranges::sort(candidates, greater<>{}, [](const auto &entry) {
        auto when = entry.second.saved;
        return tuple{when.tv_sec, when.tv_nsec, string_view(entry.first)};
    });
    // A restored plan is for repository-wide review. It cannot recover a
    // prior execution directory or approval, even when HEAD hasn't moved.
    auto &loc = current.location;
    loc.cwd = loc.root;
    vector<Plan> result;
    for (const auto &[name, baseline] : candidates) {
        if (result.size() == 48)
            break;
        auto path = state() + "/" + name;
        auto id = make_shared<Identity>(Identity{loc, baseline.hash, name, path, {}, true});
        Plan p{loc.root.path, baseline.hash, "temper/" + name, path, path, id};
        try {
            id->task = task(p, false);
            id->task->common = loc.common;
            result.push_back(std::move(p));
        } catch (const runtime_error &) {
            // Deleted, moved or stale worktrees do not hide other valid ones.
        }
    }
    return result;
}

void create(Plan &p) {
    Runtime runtime;
    auto current = source(p);
    auto &id = *p.identity;
    require(!id.task, occupied);
    auto commit = commit_at(current.repo.get(), current.commit);
    auto parent = storage_directory(true);
    check_targets(id, parent.fd);
    git_worktree_add_options options{};
    require(!git_worktree_add_options_init(&options, GIT_WORKTREE_ADD_OPTIONS_VERSION), unavailable);
    options.checkout_options.disable_filters = 1;
    options.checkout_options.checkout_strategy =
        GIT_CHECKOUT_SAFE | GIT_CHECKOUT_DONT_OVERWRITE_IGNORED | GIT_CHECKOUT_DONT_REMOVE_EXISTING;
    git_reference *raw = nullptr;
    require(!git_branch_create(&raw, current.repo.get(), p.branch.c_str(), commit.get(), 0),
            "Cannot create the task branch. Check the repository permissions or review a new plan.");
    unique_ptr<git_reference, decltype(&git_reference_free)> branch(raw, git_reference_free);
    options.ref = raw;
    git_worktree *linked = nullptr;
    require(!git_worktree_add(&linked, current.repo.get(), id.name.c_str(), p.path.c_str(), &options),
            "Cannot create the worktree. The task branch or a partial checkout may remain.");
    unique_ptr<git_worktree, decltype(&git_worktree_free)> owner(linked, git_worktree_free);
    auto created = make_shared<Identity>(id);
    created->task = task(p, true);
    source(p);
    save_base(parent.fd, id);
    p.identity = std::move(created);
}

void validate_source(const Plan &p) {
    Runtime runtime;
    source(p);
}

void validate_start(const Plan &p) {
    Runtime runtime;
    require(p.identity && p.identity->task);
    task(p, true);
}

void validate(const Plan &p) {
    Runtime runtime;
    require(p.identity && p.identity->task);
    task(p, false);
}

int directory_fd(const Plan &p) {
    verify(p);
    require(p.identity->task.has_value());
    return p.identity->task->cwd.pin->fd;
}
} // namespace temper::task_tree
