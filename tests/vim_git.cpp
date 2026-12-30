#include "vim_git.hpp"
#include "project_search.hpp"
#include <algorithm>
#include <cassert>
#include <filesystem>
#include <fstream>
#include <git2.h>
#include <iostream>
#include <sys/stat.h>

using namespace std;
namespace fs = filesystem;
using namespace temper::vim_git;

namespace {
void put(const fs::path &path, const string &body) {
    ofstream out(path, ios::binary);
    out << body;
    out.close();
    assert(out);
}

void verify(const fs::path &home) {
    auto root = home / "project", dir = root / "src";
    fs::create_directories(dir);
    git_repository *repo = nullptr;
    git_repository_init_options opts{};
    assert(!git_repository_init_options_init(&opts, GIT_REPOSITORY_INIT_OPTIONS_VERSION));
    opts.initial_head = "main";
    assert(!git_repository_init_ext(&repo, root.c_str(), &opts));
    git_index *index = nullptr;
    assert(!git_repository_index(&index, repo));
    auto stage = [&](const string &name, const string &bytes, unsigned mode = GIT_FILEMODE_BLOB) {
        git_index_entry entry{};
        entry.path = name.c_str();
        entry.mode = mode;
        assert(!git_index_add_from_buffer(index, &entry, bytes.data(), bytes.size()));
        assert(!git_index_write(index));
    };
    auto status = [&](const Changes &changes, const string &name) -> char {
        assert(changes.notice.empty() && !changes.capped);
        auto row = ranges::find(changes.files, name, &File::path);
        return row == changes.files.end() ? 0 : row->change;
    };
    auto reject = [&](const string &path) {
        auto result = preview(dir, "HEAD", path);
        assert(!result.notice.empty() && result.text.empty() && result.hunks.empty());
    };
    put(root / "outside", "private\n");
    put(root / ".gitignore", "*.tmp\nbuild/\n");
    put(dir / "ignored.tmp", "private\n");
    fs::create_directories(dir / "build");
    put(dir / "build/x", "private\n");
    const string path = "中文 [a]*?.txt";
    string old;
    for (int i = 1; i <= 30; ++i)
        old += "original line " + to_string(i) + "\n";
    put(dir / path, old);
    auto unborn = changes(dir);
    assert(unborn.root == dir && unborn.oid.empty() && unborn.files.size() == 1 &&
           status(unborn, path) == '?');
    auto added = preview(dir, "HEAD", path);
    assert(added.notice.empty() && added.hunks.size() == 1 && added.hunks.front().line == 1);
    stage("src/" + path, old);
    assert(status(changes(dir), path) == 'A');
    for (auto name : {"delete", "stage", "net", "exec", "tracked.tmp", "branch"}) {
        put(dir / name, "v1\n");
        stage("src/"s + name, "v1\n");
    }
    git_signature *author = nullptr;
    assert(!git_signature_new(&author, "Alice", "alice@example.invalid", 1700000000, 0));
    auto commit = [&](const git_commit *parent = nullptr) {
        git_oid id{}, tree_id{};
        git_tree *tree = nullptr;
        assert(!git_index_write_tree(&tree_id, index));
        assert(!git_tree_lookup(&tree, repo, &tree_id));
        assert(!git_commit_create_v(&id, repo, "HEAD", author, author, nullptr, "Test", tree, parent ? 1 : 0,
                                    parent));
        git_tree_free(tree);
        return id;
    };
    auto id = commit();
    const string first = git_oid_tostr_s(&id);
    git_commit *previous = nullptr;
    assert(!git_commit_lookup(&previous, repo, &id));
    for (auto name : {"refs/heads/base", "refs/heads/origin", "refs/remotes/origin/base", "refs/heads/shared",
                      "refs/tags/shared"}) {
        git_reference *raw = nullptr;
        assert(!git_reference_create(&raw, repo, name, &id, false, nullptr));
        git_reference_free(raw);
    }
    git_oid tag{};
    assert(!git_tag_create(&tag, repo, "annotated", reinterpret_cast<git_object *>(previous), author,
                           "This is a tag.", false));
    put(dir / "branch", "v2\n");
    stage("src/branch", "v2\n");
    auto tip = commit(previous);
    const string latest = git_oid_tostr_s(&tip);
    git_commit_free(previous);
    git_signature_free(author);
    assert(changes(dir).files.empty());
    for (const auto &ref :
         vector<string>{"base", "refs/heads/base", "origin", "origin/base", "refs/remotes/origin/base",
                        "annotated", "refs/tags/annotated", "refs/tags/shared", first}) {
        auto result = changes(dir, ref);
        assert(result.oid == first && result.files.size() == 1 && status(result, "branch") == 'M');
        auto diff = preview(dir, ref, "branch");
        assert(diff.oid == first && diff.text.find("-v1\n+v2") != string::npos);
    }
    for (const auto &ref :
         vector<string>{"", "HEAD~1", "main^", "main@{1}", "refs/stash", "shared", "@", "refs/heads/../main",
                        "main;ls", "bad\nname", "-a", "HEAD:outside", "head\0x"s, "refs/heads/main..base",
                        first.substr(0, 10), git_oid_tostr_s(&tag)}) {
        auto result = changes(dir, ref);
        assert(!result.notice.empty() && result.files.empty());
    }
    auto marker = home / "unexpected";
    git_config *config = nullptr;
    assert(!git_repository_config(&config, repo));
    string command = "echo bad > '" + marker.string() + "'";
    for (auto key : {"diff.external", "diff.fixture.textconv", "filter.fixture.clean", "core.fsmonitor"})
        assert(!git_config_set_string(config, key, command.c_str()));
    git_config_free(config);
    put(root / ".gitattributes", "*.txt filter=fixture diff=fixture\n");

    stage("src/stage", "v2\n");
    put(dir / "stage", "v2\n");
    stage("src/net", "staged only\n");
    stage("src/added", "index only\n");
    put(dir / "added", "on disk\n");
    put(dir / "tracked.tmp", "v2\n");
    put(dir / "free", "new\n");
    assert(!chmod((dir / "exec").c_str(), 0755));
    fs::remove(dir / "delete");
    string next = old;
    next.replace(next.find("original line 3\n"), 15, "line three");
    next.replace(next.find("original line 24\n"), 16, "line 24\u202E");
    put(dir / path, next);
    auto result = changes(dir / ".", "main");
    assert(result.root == dir && result.oid == latest && result.files.size() == 7);
    assert(status(result, "outside") == 0 && status(result, "net") == 0 && status(result, "added") == 'A');
    assert(status(result, "stage") == 'M' && status(result, "delete") == 'D' &&
           status(result, "free") == '?');
    assert(status(result, "exec") == 'M' && status(result, "tracked.tmp") == 'M' &&
           status(result, path) == 'M');
    // Only scan eligible working paths, including unchanged lines in a
    // changed file. The unchanged branch file and ignored files do not match.
    using namespace temper::project_search;
    Options scope{"v2", Case::Smart, false, false, "", true};
    auto hits = scan(dir, scope, nullptr);
    assert(hits.error.empty() && hits.items.size() == 2 && hits.items[0].path == dir / "stage" &&
           hits.items[1].path == dir / "tracked.tmp");
    scope.glob = "*.tmp";
    assert(scan(dir, scope, nullptr).items.size() == 1);
    scope.query = "private";
    assert(scan(dir, scope, nullptr).items.empty());
    scope = Options{"^original line 30$", Case::Smart, true, false, "", true};
    hits = scan(dir, scope, nullptr);
    assert(hits.items.size() == 1 && hits.items.front().line == 30 && hits.items.front().path == dir / path);
    scope = Options{"new", Case::Smart, false, false, "", true};
    hits = scan(dir, scope, nullptr);
    assert(hits.items.size() == 1 && hits.items.front().path == dir / "free");
    assert(!scan(dir, scope, nullptr, 0).error.empty());
    assert(!scan(home, scope, nullptr).error.empty());
    auto all = changes(root);
    assert(all.root == root && status(all, "outside") == '?' && status(all, "src/added") == 'A');
    assert(preview(root, latest, "src/added").text.find("+on disk") != string::npos);
    assert(preview(dir, latest, "added").text.find("+on disk") != string::npos);
    assert(preview(dir, latest, "delete").text.find("-v1") != string::npos);
    auto hunks = preview(dir, "HEAD", path);
    assert(hunks.notice.empty() && hunks.oid == latest && hunks.hunks.size() == 2);
    assert(hunks.hunks[0].line == 3 && hunks.hunks[1].line == 24);
    assert(hunks.hunks[0].text.find("+line three") != string::npos);
    assert(hunks.hunks[0].text.find("+line 24") == string::npos && hunks.hunks[1].summary.starts_with("@@ "));
    assert(hunks.hunks[1].text.find("+line 24\\u{202E}") != string::npos);
    put(dir / path, old.substr(0, old.find("original line 29")));
    auto removed = preview(dir, latest, path);
    assert(removed.hunks.size() == 1 && removed.hunks[0].line == 28);
    put(dir / path, "a\0b"s);
    auto binary = preview(dir, latest, path);
    assert(binary.notice.find("Binary") != string::npos && binary.hunks.empty());
    put(dir / path, string(4 * 1024 * 1024 + 1, 'x'));
    reject(path);
    put(dir / path, old);
    fs::create_symlink(root / "outside", dir / "file-link");
    fs::create_directory_symlink(root, dir / "dir-link");
    fs::create_directory_symlink(dir, home / "alias");
    fs::create_directories(dir / "nested/.git");
    put(dir / "nested/secret", "secret\n");
    assert(!mkfifo((dir / "fifo").c_str(), 0600));
    for (auto bad : {"file-link", "dir-link/outside", "fifo", "nested/secret", "../outside", "/outside",
                     "build/x", "ignored.tmp", "./stage", ".git/config", "x/../stage", "x//y", ""})
        reject(bad);
    auto safe = changes(dir);
    assert(safe.skipped >= 4 && !status(safe, "nested/secret") && !status(safe, "file-link"));
    assert(!changes(home / "alias").notice.empty());
    auto conflict = *git_index_get_bypath(index, "src/delete", 0);
    conflict.path = "src/delete";
    assert(!git_index_conflict_add(index, &conflict, &conflict, nullptr));
    assert(!git_index_write(index));
    auto written = fs::last_write_time(root / ".git/index");
    assert(status(changes(dir), "delete") == '!');
    reject("delete");
    assert(fs::last_write_time(root / ".git/index") == written);
    g_autoptr(GCancellable) cancel = g_cancellable_new();
    g_cancellable_cancel(cancel);
    assert(changes(dir, "HEAD", cancel).notice == "Cancelled");
    assert(preview(dir, "HEAD", path, cancel).notice == "Cancelled");
    assert(!mkfifo((dir / ".gitignore").c_str(), 0600));
    assert(!changes(dir).notice.empty());
    assert(!fs::exists(marker));
    git_index_free(index);
    git_repository_free(repo);
}
} // namespace

int main() {
    g_autofree char *home = g_dir_make_tmp("temper-vim-git-XXXXXX", nullptr);
    assert(home);
    for (auto key : {"HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME"})
        assert(g_setenv(key, home, true));
    assert(git_libgit2_init() > 0);
    for (auto level : {GIT_CONFIG_LEVEL_SYSTEM, GIT_CONFIG_LEVEL_GLOBAL, GIT_CONFIG_LEVEL_XDG})
        assert(!git_libgit2_opts(GIT_OPT_SET_SEARCH_PATH, level, home));
    verify(home);
    git_libgit2_shutdown();
    fs::remove_all(home);
    cout << "Vim Git comparisons and hunk locations passed\n";
}
