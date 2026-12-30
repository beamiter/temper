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
constexpr const char *git_overrides[] = {"GIT_INDEX_FILE",       "GIT_DIR",
                                         "GIT_COMMON_DIR",       "GIT_WORK_TREE",
                                         "GIT_OBJECT_DIRECTORY", "GIT_ALTERNATE_OBJECT_DIRECTORIES",
                                         "GIT_NAMESPACE",        "GIT_QUARANTINE_PATH"};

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

optional<string> indexed(const fs::path &root, const string &name) {
    git_repository *repo = nullptr;
    git_index *idx = nullptr;
    assert(!git_repository_open(&repo, root.c_str()));
    assert(!git_repository_index(&idx, repo));
    optional<string> result;
    if (auto *entry = git_index_get_bypath(idx, name.c_str(), 0)) {
        git_blob *blob = nullptr;
        assert(!git_blob_lookup(&blob, repo, &entry->id));
        result = string(static_cast<const char *>(git_blob_rawcontent(blob)), git_blob_rawsize(blob));
        git_blob_free(blob);
    }
    git_index_free(idx);
    git_repository_free(repo);
    return result;
}

void change(const Preview &p, optional<size_t> hunk = nullopt) {
    if (!p.edit)
        throw runtime_error("No edit: " + p.notice);
    auto error = temper::git_view::apply(p.edit, hunk);
    if (!error.empty())
        throw runtime_error(error);
}

void transaction_checks(const fs::path &root, const string &middle) {
    const string path = "src/code";
    auto pick = [&](Area area, const string &name) { return inspect(status(root.string()), area, name); };
    auto update = [&](Area area, const string &name, optional<size_t> hunk = nullopt) {
        change(pick(area, name), hunk);
    };
    auto git = root / ".git";
    auto lock = git / "index.lock";
    auto original = contents(git / "index");
    auto head = contents(git / "HEAD");
    auto disk = contents(root / path);
    auto staged = pick(Area::staged, path);
    auto work = pick(Area::unstaged, path);
    assert(work.edit && staged.edit);
    auto reject = [&](const Preview &p, optional<size_t> hunk = nullopt) {
        auto before = contents(git / "index");
        assert(!temper::git_view::apply(p.edit, hunk).empty());
        assert(contents(git / "index") == before);
    };
    reject(staged, 2);
    reject({});
    // A redirection can be present at preview time or appear after the user
    // has reviewed an ordinary local diff. Keep both indexes intact.
    auto alternate = git / "alternate-index";
    fs::copy_file(git / "index", alternate);
    for (const char *key : git_overrides) {
        assert(g_setenv(key, alternate.c_str(), true));
        auto readonly = pick(Area::unstaged, path);
        assert(!readonly.edit && readonly.text == work.text && readonly.notice.find(key) != string::npos);
        assert(!pick(Area::staged, path).edit);
        reject(work, 0);
        reject(staged);
        assert(contents(alternate) == original && !fs::exists(lock) &&
               !fs::exists(git / "alternate-index.lock"));
        g_unsetenv(key);
    }
    ofstream(lock) << "another Git process";
    // A stale confirmation must fail before trying to acquire either lock.
    assert(g_setenv("GIT_INDEX_FILE", alternate.c_str(), true));
    auto error = temper::git_view::apply(work.edit, nullopt);
    assert(error.find("GIT_INDEX_FILE") != string::npos && contents(lock) == "another Git process");
    g_unsetenv("GIT_INDEX_FILE");
    reject(work);
    assert(contents(lock) == "another Git process");
    fs::remove(lock);
    ofstream(root / path) << "changed during review\n";
    reject(work);
    assert(contents(root / path) == "changed during review\n" && !fs::exists(lock));
    ofstream(root / path) << disk;
    assert(contents(git / "index") == original);
    change(staged, 1);
    assert(indexed(root, path) == "in-index\n" + middle + "last\n");
    reject(staged, 1);
    reject(work);
    update(Area::unstaged, path, 0);
    assert(indexed(root, path) == "in-working-file\n" + middle + "last\n");
    update(Area::staged, path);
    assert(indexed(root, path) == "first\n" + middle + "last\n");
    update(Area::unstaged, path, 1);
    assert(indexed(root, path) == "first\n" + middle + "index-tail\n");
    update(Area::unstaged, path);
    assert(indexed(root, path) == disk && contents(root / path) == disk);
    assert(indexed(root, "src/new") == "created\n");
    assert(!indexed(root, "stage-delete") && indexed(root, "work-delete") == "working removal\n");
    update(Area::staged, "stage-delete");
    assert(indexed(root, "stage-delete") == "staged removal\n" && !fs::exists(root / "stage-delete"));
    update(Area::unstaged, "work-delete");
    assert(!indexed(root, "work-delete") && !fs::exists(root / "work-delete"));
    update(Area::staged, "src/new");
    assert(!indexed(root, "src/new") && contents(root / "src/new") == "created\n");
    auto untracked = pick(Area::untracked, "new dir/[1].txt");
    auto unrelated = pick(Area::untracked, "new dir/1.txt");
    reject(untracked, 0);
    change(untracked);
    // A change elsewhere in the index must not be lost when a picker is stale.
    reject(unrelated);
    assert(indexed(root, "new dir/[1].txt") == "literal\n" && !indexed(root, "new dir/1.txt"));
    update(Area::staged, "new dir/[1].txt");
    assert(!indexed(root, "new dir/[1].txt"));
    ofstream(root / "empty");
    update(Area::untracked, "empty");
    assert(indexed(root, "empty") == "");
    update(Area::staged, "empty");
    assert(!indexed(root, "empty") && fs::file_size(root / "empty") == 0);

    // Different line counts on both sides, a CRLF and no final newline.
    update(Area::staged, path);
    string modified = "insert\r\nfirst\n" + middle + "tail without newline";
    ofstream(root / path) << modified;
    update(Area::unstaged, path, 1);
    assert(indexed(root, path) == "first\n" + middle + "tail without newline");
    update(Area::unstaged, path, 0);
    assert(indexed(root, path) == modified);
    update(Area::staged, path, 0);
    assert(indexed(root, path) == "first\n" + middle + "tail without newline");
    assert(contents(root / path) == modified && contents(git / "HEAD") == head);
    ofstream(root / ".gitattributes") << "src/code filter=custom\n";
    assert(!pick(Area::unstaged, path).edit);
    assert(!pick(Area::untracked, "many-lines").edit);
    assert(!pick(Area::untracked, "link").edit);
    assert(!pick(Area::untracked, "binary").edit);
    assert(!fs::exists(lock));
    for (auto &entry : fs::directory_iterator(git))
        assert(!entry.path().filename().string().starts_with("temper-index-"));
}

} // namespace

int main() {
    for (auto *key : git_overrides)
        g_unsetenv(key);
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
    // A brand new repository has no HEAD commit or index on disk.
    change(inspect(status(root.string()), Area::untracked, "src/code"));
    assert(indexed(root, "src/code") == contents(root / "src/code"));
    change(inspect(status(root.string()), Area::staged, "src/code"));
    assert(!indexed(root, "src/code") && !fs::exists(root / ".git/refs/heads/branch"));
    assert(!git_index_read(index, 1));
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
    transaction_checks(root, middle);
    git_libgit2_shutdown();
    fs::remove_all(tmp);
}
