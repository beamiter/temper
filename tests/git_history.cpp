#include "git_history.hpp"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <git2.h>
#include <iostream>

namespace fs = std::filesystem;
using namespace std;
using namespace temper::git_history;

namespace {
struct Fixture {
    git_repository *repo{};
    git_index *index{};
    int sequence = 0;
    explicit Fixture(const fs::path &root) {
        git_repository_init_options options{};
        assert(!git_repository_init_options_init(&options, GIT_REPOSITORY_INIT_OPTIONS_VERSION));
        options.flags = GIT_REPOSITORY_INIT_MKPATH;
        options.initial_head = "main";
        assert(!git_repository_init_ext(&repo, root.c_str(), &options));
        assert(!git_repository_index(&index, repo));
    }
    ~Fixture() {
        git_index_free(index);
        git_repository_free(repo);
    }

    void set(const string &name, const string &bytes) {
        git_index_entry entry{};
        entry.path = name.c_str();
        entry.mode = GIT_FILEMODE_BLOB;
        assert(!git_index_add_from_buffer(index, &entry, bytes.data(), bytes.size()));
    }

    string commit(const string &title, const string &author, bool detached = false,
                  const string &second = {}) {
        git_oid tree_id{}, id{}, previous{};
        git_tree *tree = nullptr;
        git_signature *who = nullptr;
        assert(!git_index_write_tree(&tree_id, index));
        assert(!git_tree_lookup(&tree, repo, &tree_id));
        assert(!git_signature_new(&who, author.c_str(), "user@example.invalid", 1700000000 + sequence++, 0));
        git_commit *parent = nullptr, *other = nullptr;
        if (!git_reference_name_to_id(&previous, repo, "HEAD"))
            assert(!git_commit_lookup(&parent, repo, &previous));
        if (!second.empty()) {
            assert(!git_oid_fromstr(&previous, second.c_str()));
            assert(!git_commit_lookup(&other, repo, &previous));
        }
        assert(!git_commit_create_v(&id, repo, detached ? nullptr : "HEAD", who, who, nullptr, title.c_str(),
                                    tree,
                                    other    ? 2
                                    : parent ? 1
                                             : 0,
                                    parent, other));
        git_commit_free(other);
        git_commit_free(parent);
        git_signature_free(who);
        git_tree_free(tree);
        return git_oid_tostr_s(&id);
    }
};

void ok(const Detail &view) {
    if (!view.notice.empty())
        cerr << view.notice << "\n";
    assert(view.notice.empty() && !view.text.empty() && view.files);
    assert(g_utf8_validate(view.text.data(), view.text.size(), nullptr));
    for (const auto *p = view.text.c_str(); *p; p = g_utf8_next_char(p)) {
        auto c = g_utf8_get_char(p);
        assert(c == '\n' || (!g_unichar_iscntrl(c) && g_unichar_type(c) != G_UNICODE_FORMAT));
    }
}

void verify(const fs::path &home) {
    auto root = home / "project";
    Fixture f(root);
    assert(!log(root).notice.empty());
    fs::create_directory(root / "src");
    string path = "src/文 [a]*?.txt";
    string other = "src/文 abc.txt";
    f.set(path, "first\nsecond\nlast");
    f.set(other, "different\n");
    string initial = f.commit("Initial subject\n\nNot the summary", "MÉI");
    f.set(path, "first\n第二行\nlast");
    auto edited = f.commit("Updated \u202e here", "Pat");
    f.set(other, "different\nanother\n");
    auto tip = f.commit("Other file", "Test");
    ofstream(root / path) << "unstaged contents never appear in history";
    auto marker = home / "unexpected";
    auto script = "echo bad > '" + marker.string() + "'";
    git_config *config = nullptr;
    assert(!git_repository_config(&config, f.repo));
    for (auto key : {"diff.external", "diff.fixture.textconv", "filter.fixture.clean", "core.fsmonitor"})
        assert(!git_config_set_string(config, key, script.c_str()));
    git_config_free(config);
    ofstream(root / ".gitattributes") << "*.txt filter=fixture diff=fixture\n";

    auto history = log(root / "src");
    assert(history.root == root && history.head == tip && history.items.size() == 3 && !history.capped);
    assert(history.items.front().id == tip && history.items.front().date.starts_with("2023-11-14"));
    assert(history.items.back().summary == "Initial subject" && history.items.back().author == "MÉI");
    assert(history.items[1].summary.find("\u202e") == string::npos);
    assert(log(root, "INITIAL").items.size() == 1);
    assert(log(root, "méi").items.size() == 1);
    assert(log(root, edited.substr(0, 13)).items.size() == 1);
    assert(log(root, "Not the summary").items.empty());
    auto filtered = log(root, "", path);
    assert(filtered.items.size() == 2 && filtered.items[0].id == edited);
    assert(log(root, "other file", path).items.empty());
    assert(log(root, "", "src/*").items.empty());
    for (auto invalid :
         {"/etc/passwd", "../src", "src/../foo", ".git/index", "./src", "src//x", "src/", "line\nbreak"}) {
        assert(!log(root, "", invalid).notice.empty());
        assert(!patch(root, edited, invalid).notice.empty());
        assert(!blame(root, edited, invalid).notice.empty());
    }

    auto original = patch(root, initial, path);
    ok(original);
    assert(original.added == 3 && !original.removed && original.files == 1);
    assert(original.text.find("+first\n") != string::npos && original.text.find("different") == string::npos);
    auto changed = patch(root, edited);
    ok(changed);
    assert(changed.files == 1 && changed.added == 1 && changed.removed == 1);
    assert(changed.text.find("-second\n+第二行") != string::npos);
    auto first = blame(root, initial, path);
    ok(first);
    assert(first.text.find("MÉI") != string::npos && first.text.find("second") != string::npos);
    auto attribution = blame(root, tip, path);
    ok(attribution);
    assert(attribution.text.find("1  " + initial + "  MÉI  first") != string::npos);
    assert(attribution.text.find("2  " + edited + "  Pat  第二行") != string::npos);
    assert(attribution.text.find("3  " + initial + "  MÉI  last") != string::npos);
    assert(attribution.text.find("unstaged") == string::npos);
    assert(!blame(root, tip, "").notice.empty());
    assert(!patch(root, initial.substr(0, 8)).notice.empty());

    f.set("branch", "from side\n");
    auto side = f.commit("Side branch", "Alex", true);
    assert(!patch(root, side).notice.empty() && !blame(root, side, path).notice.empty());
    auto merge = f.commit("Merge", "Pat", false, side);
    assert(log(root, "side branch").items.size() == 1);
    auto merged = patch(root, merge);
    ok(merged);
    assert(merged.files == 1 && merged.added == 1 && merged.text.find("+from side") != string::npos);
    assert(!git_index_remove_bypath(f.index, path.c_str()));
    auto deleted = f.commit("Delete", "Pat");
    auto deletion = patch(root, deleted, path);
    ok(deletion);
    assert(!deletion.added && deletion.removed == 3);
    assert(!blame(root, deleted, path).notice.empty());

    f.set("binary", string("a\0b", 3));
    f.set("control", "text\t\033[31m\u202Etest\r\n");
    f.set("big", string(4 * 1024 * 1024 + 1, 'x'));
    f.set("lines", string(4200, '\n'));
    auto special = f.commit("Unusual content", "Pat");
    ok(patch(root, special, "control"));
    ok(blame(root, special, "control"));
    assert(!patch(root, special, "binary").notice.empty());
    assert(!blame(root, special, "binary").notice.empty());
    assert(!patch(root, special, "big").notice.empty());
    assert(!blame(root, special, "big").notice.empty());
    assert(!blame(root, special, "lines").notice.empty());
    assert(!fs::exists(marker));
    f.set("trace", "A\nB\nC\nD\nE\nF\n");
    auto intro = f.commit("Introduce", "Author");
    f.set("trace", "first\nA\nC\nD\nchanged\nF\nend\n");
    auto replace = f.commit("Replace", "Author");
    f.set("trace", "A\nadded\nC\nchanged\nF\nend\n");
    auto final = f.commit("Edit", "Author");
    auto rows = blame(root, final, "trace");
    ok(rows);
    assert(rows.text.find("1  " + intro) != string::npos);
    assert(rows.text.find("2  " + final) != string::npos);
    assert(rows.text.find("3  " + intro) != string::npos);
    assert(rows.text.find("4  " + replace) != string::npos);
    assert(rows.text.find("5  " + intro) != string::npos);
    assert(rows.text.find("6  " + replace) != string::npos);
    for (unsigned i = 0; i < 252; ++i)
        f.commit("Unchanged tree", "Pat");
    auto capped = log(root);
    assert(capped.capped && capped.items.size() == 250 && !capped.notice.empty());
    assert(log(root, "initial").items.size() == 1);
    auto limited = blame(root, capped.head, "trace");
    assert(limited.notice.find("boundary") != string::npos);
    assert(limited.text.find(capped.items[127].id) != string::npos);
}
} // namespace

int main() {
    g_autofree char *home = g_dir_make_tmp("temper-git-history-XXXXXX", nullptr);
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
