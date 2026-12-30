#include "task_tree.hpp"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <git2.h>
#include <glib.h>
#include <stdexcept>
#include <sys/stat.h>

namespace fs = std::filesystem;
using namespace std;
using namespace temper::task_tree;

namespace {
template <class F> void rejects(F f) {
    try {
        f();
        assert(false);
    } catch (const runtime_error &) {
    }
}

using Repo = unique_ptr<git_repository, decltype(&git_repository_free)>;
Repo open_repo(const fs::path &root) {
    git_repository *repo = nullptr;
    assert(!git_repository_open(&repo, root.c_str()));
    return {repo, git_repository_free};
}

void stage(git_repository *repo, const char *path) {
    git_index *index = nullptr;
    assert(!git_repository_index(&index, repo));
    assert(!git_index_add_bypath(index, path));
    assert(!git_index_write(index));
    git_index_free(index);
}

git_oid commit(git_repository *repo, const git_oid *parent = nullptr) {
    git_index *index = nullptr;
    git_oid tree_id{}, id{};
    assert(!git_repository_index(&index, repo));
    assert(!git_index_write_tree(&tree_id, index));
    git_index_free(index);
    git_tree *tree = nullptr;
    git_signature *who = nullptr;
    assert(!git_tree_lookup(&tree, repo, &tree_id));
    assert(!git_signature_new(&who, "Temper", "temper@example.invalid", 1700000000, 0));
    const git_commit *parents[] = {nullptr};
    git_commit *prev = nullptr;
    if (parent) {
        assert(!git_commit_lookup(&prev, repo, parent));
        parents[0] = prev;
    }
    assert(!git_commit_create(&id, repo, "HEAD", who, who, nullptr, "test", tree, parent ? 1 : 0, parents));
    git_commit_free(prev);
    git_signature_free(who);
    git_tree_free(tree);
    return id;
}

string read(const fs::path &path) {
    ifstream in(path, ios::binary);
    assert(in);
    return string(istreambuf_iterator<char>(in), {});
}
} // namespace

int main() {
    g_autofree char *tmp = g_dir_make_tmp("temper-worktree-XXXXXX", nullptr);
    assert(tmp);
    fs::path base(tmp), state = base / "state", root = base / "project", sub = root / "sub dir";
    g_setenv("HOME", tmp, true);
    g_setenv("XDG_STATE_HOME", state.c_str(), true);
    assert(git_libgit2_init() > 0);
    for (auto level : {GIT_CONFIG_LEVEL_SYSTEM, GIT_CONFIG_LEVEL_GLOBAL, GIT_CONFIG_LEVEL_XDG})
        assert(!git_libgit2_opts(GIT_OPT_SET_SEARCH_PATH, level, tmp));
    git_repository_init_options opts{};
    assert(!git_repository_init_options_init(&opts, GIT_REPOSITORY_INIT_OPTIONS_VERSION));
    opts.flags = GIT_REPOSITORY_INIT_MKPATH;
    opts.initial_head = "main";
    git_repository *repo = nullptr;
    assert(!git_repository_init_ext(&repo, root.c_str(), &opts));
    Repo owner(repo, git_repository_free);
    rejects([&] { plan(root); }); // Unborn branch.
    fs::create_directory(sub);
    ofstream(sub / "file") << "from HEAD\n";
    stage(repo, "sub dir/file");
    ofstream(root / ".gitattributes") << "file filter=fixture\n";
    stage(repo, ".gitattributes");
    auto first = commit(repo);
    char hash[GIT_OID_HEXSZ + 1]{};
    git_oid_tostr(hash, sizeof hash, &first);
    ofstream(sub / "file") << "staged\n";
    stage(repo, "sub dir/file");
    auto index = read(root / ".git/index");
    ofstream(sub / "file") << "modified\n";
    fs::create_directory(root / "untracked");
    fs::create_directory_symlink(sub, root / "symlink");
    rejects([&] { plan(root / "symlink"); });
    rejects([&] { plan(root / "untracked"); });
    rejects([&] { plan(root / ".git"); });
    rejects([&] { plan(base); });
    rejects([&] { plan("relative"); });
    rejects([&] { plan(string(root) + "\n"); });

    g_setenv("XDG_STATE_HOME", (root / "state").c_str(), true);
    rejects([&] { plan(root); });
    g_setenv("XDG_STATE_HOME", state.c_str(), true);
    fs::create_directory_symlink(root, state);
    rejects([&] { plan(root); });
    fs::remove(state);
    auto p = plan(sub);
    assert(retained(sub).empty());
    assert(p.root == root && p.base == hash && p.branch.starts_with("temper/task-"));
    assert(p.path == state / "temper/worktrees" / p.branch.substr(7) &&
           p.cwd == fs::path(p.path) / "sub dir");
    assert(!fs::exists(state) && !fs::exists(root / ".git/worktrees"));
    validate_source(p);
    rejects([&] { validate(p); });
    rejects([&] { validate_start(p); });
    rejects([&] { directory_fd(p); });
    auto forged = p;
    forged.path = root;
    forged.cwd = sub;
    rejects([&] { create(forged); });
    forged = p;
    forged.branch = "main";
    rejects([&] { create(forged); });
    assert(!fs::exists(state));
    g_setenv("GIT_DIR", root.c_str(), true);
    rejects([&] { plan(root); });
    rejects([&] { create(p); });
    g_unsetenv("GIT_DIR");

    // No hooks or filter commands should be run when adding a linked worktree.
    auto sentinel = base / "unexpected";
    fs::create_directories(root / ".git/hooks");
    auto hook = root / ".git/hooks/post-checkout";
    auto marker = "echo unexpected > '" + sentinel.string() + "'";
    ofstream(hook) << "#!/bin/sh\n" << marker << "\n";
    assert(!chmod(hook.c_str(), 0700));
    git_config *cfg = nullptr;
    assert(!git_repository_config(&cfg, repo));
    assert(!git_config_set_string(cfg, "filter.fixture.smudge", marker.c_str()));
    git_config_free(cfg);

    auto config = read(root / ".git/config");
    fs::create_directory_symlink(base, root / ".git/worktrees");
    rejects([&] { plan(root); });
    fs::remove(root / ".git/worktrees");

    auto prior = p;
    assert(!fs::exists(state));
    create(p);
    assert(read(root / ".git/config") == config);
    auto marker_file = p.path + ".base";
    struct stat st{};
    assert(!stat(marker_file.c_str(), &st) && (st.st_mode & 0777) == 0600 && read(marker_file) == hash);
    assert(!stat(fs::path(p.path).parent_path().c_str(), &st) && (st.st_mode & 0777) == 0700);
    auto pinned = "/proc/self/fd/" + to_string(directory_fd(p));
    assert(fs::equivalent(pinned, p.cwd));
    validate_start(p);
    validate_source(p);
    validate(p);
    assert(!fs::exists(sentinel));
    assert(read(fs::path(p.cwd) / "file") == "from HEAD\n");
    assert(read(sub / "file") == "modified\n" && read(root / ".git/index") == index);
    assert(!fs::exists(fs::path(p.path) / "untracked"));
    rejects([&] { create(p); });
    rejects([&] { create(prior); });
    rejects([&] { validate(prior); });
    g_setenv("GIT_INDEX_FILE", "/dev/null", true);
    rejects([&] { validate(p); });
    g_unsetenv("GIT_INDEX_FILE");

    auto reserved = plan(root);
    fs::create_directory(reserved.path);
    ofstream(fs::path(reserved.path) / "keep") << "must remain";
    rejects([&] { create(reserved); });
    assert(read(fs::path(reserved.path) / "keep") == "must remain");
    auto blocked = plan(sub);
    fs::create_symlink(sub / "file", blocked.path + ".base");
    rejects([&] { create(blocked); });
    assert(!fs::exists(blocked.path) && read(sub / "file") == "modified\n");

    // A retained worktree has a repository-wide review context, never an execution approval.
    auto saved = retained(sub);
    assert(saved.size() == 1);
    auto &review = saved[0];
    assert(review.root == root && review.path == p.path && review.cwd == p.path && review.base == p.base &&
           review.branch == p.branch);
    validate(review);
    assert(fs::equivalent("/proc/self/fd/" + to_string(directory_fd(review)), p.path));
    rejects([&] { create(review); });
    rejects([&] { validate_start(review); });
    assert(!chmod(marker_file.c_str(), 0644));
    assert(retained(root).empty());
    rejects([&] { validate(review); });
    assert(!chmod(marker_file.c_str(), 0600));
    for (auto invalid : {string(hash) + "\n", string(40, 'a'), string(40, 'Z'), string("truncated")}) {
        ofstream(marker_file) << invalid;
        assert(retained(root).empty());
    }
    fs::remove(marker_file);
    assert(retained(root).empty());
    fs::create_symlink(sub / "file", marker_file);
    assert(retained(root).empty());
    fs::remove(marker_file);
    ofstream(marker_file) << hash;
    assert(!chmod(marker_file.c_str(), 0600));
    validate(review);

    git_repository *separate = nullptr;
    auto unrelated = base / "separate";
    assert(!git_repository_init_ext(&separate, unrelated.c_str(), &opts));
    commit(separate);
    git_repository_free(separate);
    assert(retained(unrelated).empty());

    auto head = root / ".git/worktrees" / p.branch.substr(7) / "HEAD";
    fs::rename(head, base / "head");
    fs::create_symlink(base / "head", head);
    rejects([&] { validate(p); });
    assert(retained(root).empty());
    fs::remove(head);
    fs::rename(base / "head", head);

    auto linked = open_repo(p.path);
    assert(git_repository_is_worktree(linked.get()));
    auto other = plan(p.cwd); // A linked worktree can itself serve as the source.
    create(other);
    validate_start(other);
    assert(other.base == p.base && other.branch != p.branch && other.path != p.path);
    ofstream(fs::path(p.cwd) / "file") << "in task\n";
    stage(linked.get(), "sub dir/file");
    auto second = commit(linked.get(), &first);
    validate(p); // A task may make commits on its own branch.
    validate(review);
    assert(retained(root).size() == 2);
    assert(retained(p.cwd).size() == 2);
    rejects([&] { validate_start(p); });
    rejects([&] { validate_source(other); });
    validate_source(p);
    assert(!git_repository_set_head_detached(linked.get(), &second));
    rejects([&] { validate(p); });
    assert(retained(root).size() == 1 && retained(root)[0].path == other.path);
    assert(!git_repository_set_head(linked.get(), ("refs/heads/" + p.branch).c_str()));
    validate(p);

    fs::rename(p.cwd, base / "saved");
    fs::create_directory(p.cwd);
    rejects([&] { validate(p); });
    assert(fs::equivalent(pinned, base / "saved") && !fs::equivalent(pinned, p.cwd));
    fs::remove(p.cwd);
    fs::create_directory_symlink(sub, p.cwd);
    rejects([&] { validate(p); });
    fs::remove(p.cwd);
    fs::rename(base / "saved", p.cwd);
    validate(p);
    fs::rename(p.path, base / "linked");
    fs::create_directory_symlink(root, p.path);
    rejects([&] { validate(p); });
    fs::remove(p.path);
    fs::rename(base / "linked", p.path);
    validate(p);

    auto stale = plan(root);
    fs::rename(root, base / "saved-project");
    fs::create_directory(root);
    fs::rename(base / "saved-project/.git", root / ".git");
    rejects([&] { validate_source(stale); });
    rejects([&] { create(stale); });
    fs::rename(root / ".git", base / "saved-project/.git");
    fs::remove(root);
    fs::rename(base / "saved-project", root);
    validate_source(stale);
    assert(!git_repository_set_head_detached(repo, &first));
    rejects([&] { create(stale); }); // Same commit, different source HEAD.
    auto detached = plan(root);
    create(detached);
    validate_start(detached);
    assert(!git_repository_set_head(repo, "refs/heads/main"));
    commit(repo, &first);
    rejects([&] { validate_source(p); });
    rejects([&] { create(stale); });
    assert(!fs::exists(stale.path));
    validate(p);
    validate(review);
    assert(retained(root).size() == 3);
    assert(!fs::exists(sentinel));

    linked.reset();
    owner.reset();
    git_libgit2_shutdown();
    fs::remove_all(base);
}
