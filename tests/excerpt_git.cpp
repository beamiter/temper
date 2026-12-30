#include "excerpt_git.hpp"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <git2.h>
#include <stdexcept>
#include <sys/stat.h>

namespace fs = std::filesystem;
using namespace std;
using temper::excerpt::compare;

namespace {
void put(const fs::path &path, const string &data) {
    ofstream out(path, ios::binary);
    out << data;
    out.close();
    assert(out);
}

void rejects(const fs::path &path, bool blame = false, const string &message = {}) {
    try {
        compare(path, blame);
        assert(false);
    } catch (const runtime_error &e) {
        assert(*e.what() && g_utf8_validate(e.what(), -1, nullptr));
        assert(string(e.what()).find(message) != string::npos);
    }
}

void verify(const fs::path &home) {
    const auto root = home / "project";
    const string path = "src/中文 [a]*?.txt";
    auto file = root / path;
    fs::create_directories(file.parent_path());
    git_repository *repo = nullptr;
    git_repository_init_options options{};
    assert(!git_repository_init_options_init(&options, GIT_REPOSITORY_INIT_OPTIONS_VERSION));
    options.initial_head = "main";
    assert(!git_repository_init_ext(&repo, root.c_str(), &options));
    git_index *index = nullptr;
    assert(!git_repository_index(&index, repo));
    auto stage = [&](const string &name, const string &body, unsigned mode = GIT_FILEMODE_BLOB) {
        git_index_entry entry{};
        entry.path = name.c_str();
        entry.mode = mode;
        assert(!git_index_add_from_buffer(index, &entry, body.data(), body.size()));
        assert(!git_index_write(index));
    };
    const string original = "line one\r\nsecond\n";
    put(file, original);
    stage(path, original);
    rejects(file, false, "HEAD");
    stage("src/中文 abc.txt", "wrong path\n");
    stage("large", string(1024 * 1024 + 1, 'x'));
    stage("symlink", "large", GIT_FILEMODE_LINK);
    git_oid id{}, tree_id{};
    git_tree *tree = nullptr;
    git_signature *author = nullptr;
    assert(!git_index_write_tree(&tree_id, index));
    assert(!git_tree_lookup(&tree, repo, &tree_id));
    assert(!git_signature_new(&author, "Alice", "a@example.invalid", 1700000000, 0));
    assert(!git_commit_create_v(&id, repo, "HEAD", author, author, nullptr, "Initial", tree, 0));
    git_signature_free(author);
    git_tree_free(tree);
    string head = git_oid_tostr_s(&id);
    auto clean = compare(file, false);
    assert(clean.head == head && clean.root == root && clean.path == path);
    assert(!clean.detail.files && !clean.detail.notice.empty() && clean.detail.text.empty());

    auto marker = home / "unexpected";
    git_config *config = nullptr;
    assert(!git_repository_config(&config, repo));
    string command = "echo bad > '" + marker.string() + "'";
    for (auto key : {"diff.external", "diff.fixture.textconv", "filter.fixture.clean", "core.fsmonitor"})
        assert(!git_config_set_string(config, key, command.c_str()));
    git_config_free(config);
    put(root / ".gitattributes", "*.txt filter=fixture diff=fixture\n");

    // The index establishes tracking. Only HEAD and disk supply patch bytes.
    stage(path, "staged\nsecond\n");
    put(file, "staged\nsecond\n");
    auto staged = compare(file, false).detail;
    assert(staged.added == 1 && staged.removed == 1 && staged.text.find("+staged") != string::npos);
    put(file, "line one\nsecond\n");
    auto ending = compare(file, false).detail;
    assert(ending.added == 1 && ending.removed == 1);
    assert(ending.text.find("-line one\\u{000D}\n+line one\n") != string::npos);
    put(file, "line one\r\n工作树\u202E\n");
    auto edited = compare(file, false).detail;
    assert(edited.files == 1 && edited.added == 1 && edited.removed == 1 && edited.notice.empty());
    assert(edited.text.find("-second\n+工作树\\u{202E}") != string::npos);
    assert(edited.text.find("staged") == string::npos && edited.text.find("wrong path") == string::npos);
    auto attribution = compare(file, true);
    assert(attribution.head == head && attribution.detail.notice.empty() && attribution.path == path);
    assert(attribution.detail.text.find("2  " + head + "  Alice  second") != string::npos);
    assert(attribution.detail.text.find("工作树") == string::npos);

    put(root / "new", "disk\n");
    rejects(root / "new", false, "untracked");
    stage("new", "staged\n");
    auto added = compare(root / "new", false).detail;
    assert(added.text.find("--- /dev/null") != string::npos && added.text.find("+disk") != string::npos);
    rejects(root / "new", true, "HEAD");
    put(root / "large", "tiny\n");
    rejects(root / "large", false, "1 MiB");
    put(root / "symlink", "regular\n");
    rejects(root / "symlink");
    stage("symlink", "regular\n");
    rejects(root / "symlink", false, "HEAD");

    put(file, "a\0b"s);
    assert(compare(file, false).detail.notice.find("Binary") != string::npos);
    put(file, string(1024 * 1024, 'a'));
    assert(compare(file, false).detail.notice.find("long line") != string::npos);
    put(file, string(1024 * 1024 + 1, 'a'));
    rejects(file, false, "1 MiB");
    put(file, string(65537, '\n'));
    assert(compare(file, false).detail.notice.find("line limit") != string::npos);
    put(file, string(21000, '\n'));
    assert(compare(file, false).detail.notice.find("display limit") != string::npos);
    put(file, original);
    fs::create_symlink(file, root / "file-link");
    fs::create_directory_symlink(root, home / "alias");
    assert(!mkfifo((root / "fifo").c_str(), 0600));
    for (auto bad : {root / "file-link", home / "alias" / path, root / "fifo", root / ".git/index",
                     root / "src/.." / path, root / "./new", root / "unsafe\n", fs::path("relative")}) {
        rejects(bad);
        rejects(bad, true);
    }
    assert(!git_index_remove_bypath(index, path.c_str()));
    assert(!git_index_write(index));
    rejects(file, false, "deletion");
    rejects(file, true, "deletion");
    assert(!fs::exists(marker));
    git_index_free(index);
    git_repository_free(repo);
}
} // namespace

int main() {
    g_autofree char *home = g_dir_make_tmp("temper-excerpt-git-XXXXXX", nullptr);
    assert(home);
    for (auto key : {"HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME"})
        assert(g_setenv(key, home, true));
    assert(git_libgit2_init() > 0);
    for (auto level : {GIT_CONFIG_LEVEL_SYSTEM, GIT_CONFIG_LEVEL_GLOBAL, GIT_CONFIG_LEVEL_XDG})
        assert(!git_libgit2_opts(GIT_OPT_SET_SEARCH_PATH, level, home));
    verify(home);
    git_libgit2_shutdown();
    fs::remove_all(home);
}
