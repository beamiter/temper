#include "git_changes.hpp"
#include <algorithm>
#include <cassert>
#include <filesystem>
#include <fstream>
#include <git2.h>
#include <iterator>
#include <string_view>

namespace fs = std::filesystem;
using namespace std;
using namespace temper::git_view;

namespace {
string contents(const fs::path &path) {
    ifstream in(path, ios::binary);
    assert(in);
    return {istreambuf_iterator<char>(in), istreambuf_iterator<char>()};
}

void initial_commit(git_repository *repo, git_index *index) {
    git_oid tree_id{}, commit{};
    assert(git_index_write_tree(&tree_id, index) == 0);
    git_tree *tree = nullptr;
    git_signature *signature = nullptr;
    assert(git_tree_lookup(&tree, repo, &tree_id) == 0);
    assert(git_signature_new(&signature, "Fixture", "test@example.invalid", 1700000000, 0) == 0);
    assert(git_commit_create_v(&commit, repo, "HEAD", signature, signature, nullptr, "initial", tree, 0) ==
           0);
    git_signature_free(signature);
    git_tree_free(tree);
}

File find_file(const Status &scan, Area area, const string &path) {
    auto it =
        ranges::find_if(scan.files, [&](const File &file) { return file.area == area && file.path == path; });
    assert(it != scan.files.end());
    return *it;
}

Preview inspect(const Status &scan, Area area, const string &path) {
    return preview(scan.root, scan.head, find_file(scan, area, path));
}
} // namespace

int main() {
    g_autofree char *base = g_dir_make_tmp("temper-changes-XXXXXX", nullptr);
    assert(base);
    fs::path tmp(base), root = tmp / "working tree";
    assert(git_libgit2_init() > 0);
    for (auto level : {GIT_CONFIG_LEVEL_SYSTEM, GIT_CONFIG_LEVEL_GLOBAL, GIT_CONFIG_LEVEL_XDG})
        assert(git_libgit2_opts(GIT_OPT_SET_SEARCH_PATH, level, base) == 0);
    assert(status(tmp.string()).root.empty());
    assert(status("relative").root.empty());

    git_repository_init_options opts{};
    assert(git_repository_init_options_init(&opts, GIT_REPOSITORY_INIT_OPTIONS_VERSION) == 0);
    opts.flags = GIT_REPOSITORY_INIT_MKPATH;
    opts.initial_head = "branch";
    git_repository *repo = nullptr;
    assert(git_repository_init_ext(&repo, root.c_str(), &opts) == 0);
    git_index *index = nullptr;
    assert(git_repository_index(&index, repo) == 0);
    fs::create_directory(root / "src");
    auto write = [&](const string &name, const string &body) {
        ofstream file(root / name, ios::binary);
        file << body;
        assert(file);
    };
    string middle;
    for (int i = 1; i <= 20; ++i)
        middle += to_string(i) + "\n";
    write("src/code", "first\n" + middle + "last\n");
    write("stage-delete", "staged removal\n");
    write("work-delete", "working removal\n");
    write(".gitignore", "ignored.txt\n");
    for (const char *name : {"src/code", "stage-delete", "work-delete", ".gitignore"})
        assert(git_index_add_bypath(index, name) == 0);
    assert(git_index_write(index) == 0);
    auto unborn = status(root.string());
    assert(unborn.head == "branch");
    assert(inspect(unborn, Area::staged, "src/code").added == 22);
    initial_commit(repo, index);
    auto clean = status(root.string());
    assert(!clean.root.empty() && clean.files.empty());

    write("src/code", "in-index\n" + middle + "index-tail\n");
    write("src/new", "created\n");
    assert(git_index_add_bypath(index, "src/code") == 0);
    assert(git_index_add_bypath(index, "src/new") == 0);
    fs::remove(root / "stage-delete");
    fs::remove(root / "work-delete");
    assert(git_index_remove_bypath(index, "stage-delete") == 0);
    assert(git_index_write(index) == 0);
    git_index_free(index);
    git_repository_free(repo);
    write("src/code", "in-working-file\n" + middle + "index-tail\n");
    write("ignored.txt", "excluded\n");
    fs::create_directory(root / "new dir");
    write("new dir/[1].txt", "literal\n");
    write("new dir/1.txt", "decoy\n");
    write("binary", string("abc\0def", 7));
    write("too-big", string(1024 * 1024 + 1, 'x'));
    write("many-lines", string(5000, '\n'));
    write("control", "unsafe\x1b[31m\u202Eend\n");
    write("gone", "missing later\n");
    ofstream(tmp / "outside") << "private\n";
    fs::create_symlink(tmp / "outside", root / "link");

    auto index_bytes = contents(root / ".git/index");
    auto head_bytes = contents(root / ".git/HEAD");
    auto disk_bytes = contents(root / "src/code");
    auto scan = status((root / "src").string());
    assert(scan.head == "branch" && !scan.root.empty());
    for (const auto &file : scan.files)
        assert(!file.path.starts_with('/') && file.path != "ignored.txt");
    auto staged = inspect(scan, Area::staged, "src/code");
    assert(staged.hunks.size() == 2 && staged.hunks.front() == 0 && staged.hunks.back() > 0);
    assert(staged.added == 2 && staged.removed == 2);
    assert(staged.text.find("-first\n") != string::npos && staged.text.find("+in-index\n") != string::npos);
    assert(staged.text.find("+index-tail\n") != string::npos &&
           staged.text.find("in-working-file") == string::npos);
    auto unstaged = inspect(scan, Area::unstaged, "src/code");
    assert(unstaged.added == 1 && unstaged.removed == 1);
    assert(unstaged.text.find("-in-index\n") != string::npos);
    assert(unstaged.text.find("+in-working-file\n") != string::npos);
    assert(inspect(scan, Area::staged, "src/new").added == 1);
    assert(inspect(scan, Area::staged, "stage-delete").removed == 1);
    assert(inspect(scan, Area::unstaged, "work-delete").removed == 1);
    auto untracked = inspect(scan, Area::untracked, "new dir/[1].txt");
    assert(untracked.text.find("+literal\n") != string::npos && untracked.text.find("decoy") == string::npos);
    auto limited = inspect(scan, Area::untracked, "many-lines");
    assert(!limited.notice.empty() && limited.added < 5000 && limited.added > 0);
    auto escaped = inspect(scan, Area::untracked, "control");
    assert(escaped.text.find("\\u{001B}") != string::npos && escaped.text.find("\\u{202E}") != string::npos);
    for (const char *name : {"binary", "too-big", "link"}) {
        auto skipped = inspect(scan, Area::untracked, name);
        assert(skipped.text.empty() && !skipped.notice.empty());
    }
    for (const char *path : {"../outside", ".git/config", "ignored.txt", "/etc/passwd"}) {
        auto skipped = preview(scan.root, scan.head, {Area::untracked, path, '?'});
        assert(skipped.text.empty() && !skipped.notice.empty());
    }
    auto switched = preview(scan.root, "another-branch", find_file(scan, Area::unstaged, "src/code"));
    assert(switched.text.empty() && switched.notice.find("branch changed") != string::npos);
    fs::remove(root / "gone");
    auto stale = inspect(scan, Area::untracked, "gone");
    assert(stale.text.empty() && !stale.notice.empty());
    assert(contents(root / ".git/index") == index_bytes);
    assert(contents(root / ".git/HEAD") == head_bytes);
    assert(contents(root / "src/code") == disk_bytes);
    assert(!fs::exists(root / "stage-delete") && !fs::exists(root / "work-delete"));
    git_libgit2_shutdown();
    fs::remove_all(tmp);
}
