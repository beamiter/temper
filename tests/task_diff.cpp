#include "task_diff.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <git2.h>
#include <glib.h>
#include <iostream>
#include <sys/stat.h>

namespace fs = std::filesystem;
using namespace std;
using namespace temper::task_diff;

namespace {
void stage(git_repository *repo, const char *name) {
    git_index *index = nullptr;
    assert(!git_repository_index(&index, repo));
    assert(!git_index_add_bypath(index, name));
    assert(!git_index_write(index));
    git_index_free(index);
}

string commit(git_repository *repo, string message) {
    git_index *index = nullptr;
    git_oid tree_id{}, id{}, old{};
    git_tree *tree = nullptr;
    git_signature *author = nullptr;
    git_commit *parent = nullptr;
    assert(!git_repository_index(&index, repo));
    assert(!git_index_write_tree(&tree_id, index));
    assert(!git_tree_lookup(&tree, repo, &tree_id));
    assert(!git_signature_new(&author, "Test", "test@example.invalid", 1700000000, 0));
    if (!git_reference_name_to_id(&old, repo, "HEAD"))
        assert(!git_commit_lookup(&parent, repo, &old));
    assert(!git_commit_create_v(&id, repo, "HEAD", author, author, nullptr, message.c_str(), tree,
                                parent ? 1 : 0, parent));
    git_commit_free(parent);
    git_signature_free(author);
    git_tree_free(tree);
    git_index_free(index);
    return git_oid_tostr_s(&id);
}

string read_all(const fs::path &path) {
    ifstream in(path, ios::binary);
    assert(in);
    return {istreambuf_iterator<char>(in), {}};
}

Snapshot capture(const fs::path &dir, string base = {}) {
    auto snapshot = inspect(dir, base);
    if (!snapshot.complete)
        cerr << snapshot.notice << "\n";
    assert(snapshot.complete && snapshot.fingerprint.size() == 64 && snapshot.notice.empty());
    return snapshot;
}

void partial(const Snapshot &s, string text = {}) {
    assert(!s.complete && s.fingerprint.empty() && !s.notice.empty());
    assert(s.notice.find(text) != string::npos);
}

void verify(git_repository *repo, const fs::path &root) {
    auto dir = root / "src";
    fs::create_directory(dir);
    auto file = dir / "code";
    ofstream(file) << "initial\n";
    ofstream(root / ".gitignore") << "ignored/\n";
    ofstream(root / ".gitattributes") << "code filter=task diff=task\n";
    for (auto name : {"src/code", ".gitignore", ".gitattributes"})
        stage(repo, name);
    auto base = commit(repo, "start");
    auto initial = baseline(dir);
    assert(initial.base == base && initial.head == base && initial.root == root);
    assert(initial.notice.empty() && initial.patch.empty() && initial.fingerprint.empty());
    partial(inspect(root / ".git"));
    partial(inspect(dir, "HEAD"));
    assert(inspect(dir, "HEAD").base.empty());
    partial(inspect(dir, base.substr(0, 8)));
    partial(inspect(dir, string(40, '0')));
    auto clean = capture(dir);
    assert(clean.patch.empty() && !clean.files && !clean.added && !clean.removed);

    // A new commit with an identical tree still changes the evidence.
    auto empty = commit(repo, "no content changes");
    auto advanced = capture(root, base);
    assert(advanced.patch.empty() && advanced.head == empty && advanced.fingerprint != clean.fingerprint);
    ofstream(file) << "committed\n";
    stage(repo, "src/code");
    auto tip = commit(repo, "save");
    ofstream(file) << "staged\n";
    stage(repo, "src/code");
    ofstream(file) << "working\n";
    fs::create_directories(root / "ignored/deeper");
    ofstream(root / "ignored/deeper/private") << "not included";
    fs::create_directory(root / "extra");
    auto extra = root / "extra/中文 file";
    ofstream(extra) << "created\n";
    auto mark = root.parent_path() / "unexpected";
    string script = "echo unexpected > '" + mark.string() + "'";
    git_config *config = nullptr;
    assert(!git_repository_config(&config, repo));
    for (auto key : {"core.fsmonitor", "filter.task.clean", "diff.task.command", "diff.task.textconv"})
        assert(!git_config_set_string(config, key, script.c_str()));
    git_config_free(config);
    auto index = read_all(root / ".git/index");
    auto diff = capture(dir, base);
    assert(!fs::exists(mark) && read_all(root / ".git/index") == index);
    assert(diff.root == root && diff.base == base && diff.head == tip && diff.files == 2);
    assert(diff.added == 4 && diff.removed == 3);
    for (auto text : {"[Committed] src/code", "-initial", "+committed", "[Staged]", "+staged",
                      "[Working tree]", "+working", "[Untracked] extra/中文 file", "+created"})
        assert(diff.patch.find(text) != string::npos);
    assert(diff.patch.find("not included") == string::npos);
    assert(capture(root).patch.find("[Committed]") == string::npos);
    fs::remove(extra);
    ofstream(extra) << "created\n";
    ofstream(root / "ignored/deeper/private") << "still ignored";
    assert(capture(root, base).fingerprint == diff.fingerprint);
    fs::rename(extra, root / "extra/renamed");
    assert(capture(root, base).fingerprint != diff.fingerprint);
    fs::rename(root / "extra/renamed", extra);
    auto time = fs::last_write_time(extra);
    ofstream(extra) << "changed\n";
    fs::last_write_time(extra, time);
    assert(capture(root, base).fingerprint != diff.fingerprint);
    ofstream(extra) << "created\n";
    assert(capture(root, base).fingerprint == diff.fingerprint);
    stage(repo, "src/code");
    auto staged = capture(root, base);
    assert(staged.fingerprint != diff.fingerprint && staged.patch.find("[Working tree]") == string::npos);
    assert(!chmod(file.c_str(), 0755));
    assert(capture(root, base).fingerprint != staged.fingerprint);
    fs::remove(file);
    assert(capture(root, base).patch.find("-working") != string::npos);
    ofstream(file) << "working\n";

    git_worktree *linked = nullptr;
    auto other = root.parent_path() / "linked";
    assert(!git_worktree_add(&linked, repo, "task", other.c_str(), nullptr));
    git_worktree_free(linked);
    assert(baseline(other / "src").root == other);
    ofstream(other / "src/code") << "linked change\n";
    auto local = capture(other, tip);
    assert(local.root == other && local.files == 1 && local.patch.find("+linked change") != string::npos);
    assert(local.patch.find("working") == string::npos);

    ofstream(extra) << "中文\t\033[31m\u202eX\r\n";
    auto visible = capture(root, tip);
    assert(g_utf8_validate(visible.patch.data(), visible.patch.size(), nullptr));
    assert(visible.patch.find('\033') == string::npos && visible.patch.find("\\u{202E}") != string::npos);
    ofstream(extra) << string("a\0b", 3);
    partial(inspect(root), "Binary");
    ofstream(extra) << string(9000, 'x');
    partial(inspect(root), "truncated");
    {
        ofstream long_diff(extra);
        string row(600, 'x');
        for (int i = 0; i < 4096; ++i)
            long_diff << row << '\n';
    }
    auto truncated = inspect(root);
    partial(truncated, "truncated");
    assert(!truncated.patch.empty() && truncated.patch.size() <= 2 * 1024 * 1024);
    fs::resize_file(extra, 64 * 1024 * 1024);
    partial(inspect(root), "4 MiB");
    assert(baseline(dir).base == tip); // No worktree scan.
    fs::remove(extra);
    assert(!mkfifo(extra.c_str(), 0600));
    partial(inspect(root), "special");
    fs::remove(extra);
    fs::create_symlink(other / "src/code", extra);
    auto symlink = inspect(root);
    partial(symlink, "symlinks");
    assert(symlink.patch.find("linked change") == string::npos);
    fs::remove(extra);
    fs::create_directory(extra);
    ofstream(extra / ".git") << "gitdir: not followed\n";
    ofstream(extra / "data") << "private nested content";
    auto nested = inspect(root);
    partial(nested, "nested");
    assert(nested.patch.find("private nested content") == string::npos);
    fs::remove_all(extra);

    git_index *conflicted = nullptr;
    assert(!git_repository_index(&conflicted, repo));
    auto entry = *git_index_get_bypath(conflicted, "src/code", 0);
    entry.path = "src/code";
    assert(!git_index_conflict_add(conflicted, &entry, &entry, &entry));
    assert(!git_index_write(conflicted));
    git_index_free(conflicted);
    partial(inspect(root), "conflict");
    assert(!fs::exists(mark));
}
} // namespace

int main() {
    g_autofree char *home = g_dir_make_tmp("temper-task-diff-XXXXXX", nullptr);
    assert(home);
    auto root = fs::path(home) / "test";
    for (auto key : {"HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME"})
        assert(g_setenv(key, home, true));
    assert(git_libgit2_init() > 0);
    for (auto level : {GIT_CONFIG_LEVEL_SYSTEM, GIT_CONFIG_LEVEL_GLOBAL, GIT_CONFIG_LEVEL_XDG})
        assert(!git_libgit2_opts(GIT_OPT_SET_SEARCH_PATH, level, home));
    partial(inspect(home));
    partial(inspect("relative"));
    git_repository *repo = nullptr;
    git_repository_init_options opts{};
    assert(!git_repository_init_options_init(&opts, GIT_REPOSITORY_INIT_OPTIONS_VERSION));
    opts.flags = GIT_REPOSITORY_INIT_MKPATH;
    opts.initial_head = "main";
    assert(!git_repository_init_ext(&repo, root.c_str(), &opts));
    assert(baseline(root).base.empty());
    partial(inspect(root));
    verify(repo, root);
    git_repository_free(repo);
    git_libgit2_shutdown();
    fs::remove_all(home);
}
