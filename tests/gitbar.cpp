#include "gitbar.hpp"
#include <cassert>
#include <filesystem>
#include <git2.h>
#include <vector>

using namespace temper;
using namespace std;
namespace fs = std::filesystem;

namespace {
git_oid commit_empty_tree(git_repository *repo) {
    git_treebuilder *builder = nullptr;
    git_oid tree_id{}, commit{};
    assert(git_treebuilder_new(&builder, repo, nullptr) == 0);
    assert(git_treebuilder_write(&tree_id, builder) == 0);
    git_treebuilder_free(builder);
    git_tree *tree = nullptr;
    git_signature *who = nullptr;
    assert(git_tree_lookup(&tree, repo, &tree_id) == 0);
    assert(git_signature_new(&who, "Temper", "temper@example.invalid", 1700000000, 0) == 0);
    assert(git_commit_create_v(&commit, repo, "HEAD", who, who, nullptr, "first", tree, 0) == 0);
    git_signature_free(who);
    git_tree_free(tree);
    return commit;
}

void wait_for(const function<bool()> &done) {
    auto until = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
    while (!done() && g_get_monotonic_time() < until) {
        if (!g_main_context_iteration(nullptr, false))
            g_usleep(1000);
    }
    assert(done());
}
} // namespace

int main() {
    g_autofree char *tmp = g_dir_make_tmp("temper-gitbar-XXXXXX", nullptr);
    assert(tmp);
    fs::path base(tmp), root = base / "repo", child = root / "sub dir", linked = base / "other";
    assert(git_libgit2_init() > 0);
    for (auto level : {GIT_CONFIG_LEVEL_SYSTEM, GIT_CONFIG_LEVEL_GLOBAL, GIT_CONFIG_LEVEL_XDG})
        assert(git_libgit2_opts(GIT_OPT_SET_SEARCH_PATH, level, tmp) == 0);
    git_repository_init_options opts{};
    assert(git_repository_init_options_init(&opts, GIT_REPOSITORY_INIT_OPTIONS_VERSION) == 0);
    opts.flags = GIT_REPOSITORY_INIT_MKPATH;
    opts.initial_head = "first";
    git_repository *repo = nullptr;
    assert(git_repository_init_ext(&repo, root.c_str(), &opts) == 0);
    fs::create_directory(child);

    // A later successful request is also a FIFO barrier for absent results.
    auto *pane = G_OBJECT(g_object_new(G_TYPE_OBJECT, nullptr));
    vector<string> seen;
    auto record = [&](string name) {
        assert(g_main_context_is_owner(g_main_context_default()));
        seen.push_back(std::move(name));
    };
    auto unexpected = [](string) { assert(false); };
    request_card_branch(pane, base, unexpected);
    request_card_branch(pane, child, record);
    assert(seen.empty());
    wait_for([&] { return seen.size() == 1; });
    assert(seen.front() == "first");

    auto commit = commit_empty_tree(repo);
    git_worktree *wt = nullptr;
    assert(git_worktree_add(&wt, repo, "linked", linked.c_str(), nullptr) == 0);
    git_worktree_free(wt);
    assert(git_repository_set_head_detached(repo, &commit) == 0);
    request_card_branch(pane, child, record);
    request_card_branch(pane, linked, record);
    wait_for([&] { return seen.size() == 3; });
    char id[9]{};
    git_oid_tostr(id, sizeof id, &commit);
    assert(seen[1] == id && seen[2] == "linked");

    assert(git_repository_set_head(repo, "refs/heads/feature/next") == 0);
    request_card_branch(pane, child, unexpected);
    request_card_branch(pane, linked, unexpected);
    cancel_card_branches(pane);
    auto *closed = G_OBJECT(g_object_new(G_TYPE_OBJECT, nullptr));
    request_card_branch(closed, child, unexpected);
    g_object_unref(closed);
    request_card_branch(pane, child, record);
    wait_for([&] { return seen.size() == 4; });
    assert(seen.front() == "first" && seen.back() == "feature/next");

    // Without pumping GLib, one active and 32 pending requests fill the queue.
    seen.clear();
    for (int i = 0; i < 33; ++i)
        request_card_branch(pane, child, record);
    request_card_branch(pane, linked, unexpected);
    wait_for([&] { return seen.size() == 33; });
    request_card_branch(pane, linked, record);
    wait_for([&] { return seen.size() == 34; });
    assert(seen.back() == "linked");
    g_object_unref(pane);
    git_repository_free(repo);
    git_libgit2_shutdown();
    fs::remove_all(base);
}
