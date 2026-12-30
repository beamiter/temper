#include "vim_symbols.hpp"
#include <algorithm>
#include <cassert>
#include <filesystem>
#include <fstream>
#include <sys/stat.h>

namespace {
using namespace std;
using namespace temper::project_search;
namespace fs = std::filesystem;

void put(const fs::path &path, const string &data) {
    ofstream stream(path, ios::binary);
    stream << data;
    stream.close();
    assert(stream);
}

void locations(const fs::path &root) {
    string name = "src/示例 file.cpp";
    string path = root / name;
    put(path, "bool alphabet; int alpha;\r\nint 重试();\r\n\tvoid loop() {}\r\n"
              "int v = path / 2;\n\tvoid loop() {}\nconst char* back = \"x\\y\";\n"
              "int flag = left ? 1 : 0;\nstatic void longer(int argument);\n猫 int last;");
    string other = root / "extra.rs";
    put(other, "fn beta() {}\n");
    string index = "!_TAG_FILE_FORMAT\t2\t/extended format/\r\n";
    auto tag = [&](const string &key, const string &where) {
        index += key + '\t' + name + '\t' + where + "\r\n";
    };
    tag("last", "9");
    tag("alpha", "1;\"\tv");
    tag("重试", "/^int 重试();$/;\"\tf");
    tag("loop", "/^\tvoid loop() {}$/;\"\tf");
    tag("loop", "?^\\tvoid loop() {}$?;\"\tf");
    tag("loop", "/^\tvoid loop() {}$/;\"\tf\tline:5");
    tag("v", R"(/^int v = path \/ 2;$/)");
    tag("back", R"(/^const char* back = "x\\y";$/)");
    tag("flag", R"(?^int flag = left \? 1 : 0;$?)");
    tag("longer", R"(/^static void longer(/)");
    index += "alpha\t./" + name + "\t1\n"; // Duplicate with another spelling.
    index += "beta\t" + other + "\t/^fn beta()/;\"\tline:1";
    put(root / "tags", index);

    auto all = symbols(root, {}, nullptr);
    assert(all.error.empty() && !all.capped && !all.skipped && all.items.size() == 10);
    assert(ranges::is_sorted(all.items, {}, &Match::snippet));
    auto beta = ranges::find(all.items, "beta", &Match::snippet);
    assert(beta != all.items.end() && beta->path == other && beta->line == 1 && beta->column == 4);

    auto doc = symbols(root.string() + "/", path, nullptr);
    assert(doc.error.empty() && !doc.capped && !doc.skipped && doc.items.size() == 9);
    auto check = [&](int line, int column, const string &symbol) {
        const auto &m = doc.items.at(line - 1);
        assert(m.path == path && m.line == line && m.column == column && m.snippet == symbol);
    };
    check(1, 20, "alpha");
    check(2, 5, "重试");
    check(3, 7, "loop");
    check(4, 5, "v");
    check(5, 7, "loop");
    check(6, 13, "back");
    check(7, 5, "flag");
    check(8, 13, "longer");
    check(9, 9, "last"); // UTF-8 byte column, not the character number.

    // The line field disambiguates identical declarations when present.
    put(root / "tags", "loop\t" + name + "\t/^\tvoid loop() {}$/;\"\tf\tline:5\n");
    auto chosen = symbols(root, path, nullptr);
    assert(chosen.items.size() == 1 && chosen.items[0].line == 5);

    // A truncated prefix can match an earlier declaration of another name.
    // A nonliteral pattern may use an explicit line, but never runs as a regex.
    put(path, "\xef\xbb\xbf"
              "class Base {};\nclass Derived {};\n");
    put(root / "tags", "\xef\xbb\xbf"
                       "Derived\t" +
                           name + "\t/^class /\nBase\t" + name + "\t/\\s*Base/;\"\tc\tline:1\n");
    auto partial = symbols(root, path, nullptr);
    assert(partial.items.size() == 2 && !partial.skipped && partial.items[0].column == 7 &&
           partial.items[1].line == 2 && partial.items[1].column == 7);
}

void invalid(const fs::path &root) {
    put(root / "ok", "alpha\nnotalpha\nα alphaX\nalpha\rhidden\nalpha\u202e\n");
    put(root / "binary", "alpha\0z"s);
    put(root / "bad", "alpha\xff");
    put(root / "big", "alpha\n" + string(2 * 1024 * 1024, 'x'));
    put(root / "src/nested", "alpha");
    auto outside = root.parent_path() / "project-sibling/file";
    fs::create_directories(outside.parent_path());
    put(outside, "alpha");
    fs::create_symlink(root / "ok", root / "link");
    fs::create_directory_symlink(root / "src", root / "alias");
    assert(!mkfifo((root / "pipe").c_str(), 0600));

    vector<string> bad{"alpha\tok\t0",
                       "alpha\tok\t-1",
                       "alpha\tok\t99999999999",
                       "alpha\tok\t6",
                       "alpha\tok\t1|echo nope",
                       "alpha\tok\tcall cursor(1,1)|;\"\tline:1",
                       "alpha\tok\t/^alpha$/+1",
                       "alpha\tok\t/^al.*a$/",
                       "alpha\tok\t/\\s*alpha/;\"\tf",
                       "alpha\tok\t?^unterminated",
                       "alpha\tok\t1;\"\tline:2",
                       "alpha\tok\t1;\"\tline:0",
                       "alpha\tok\t1;\"\tline:1\tline:1",
                       "alpha\tok\t1;\"\tline:1x",
                       "alpha\tok\t1\rmore",
                       "alpha\tok\t2",
                       "alpha\tok\t3",
                       "alpha\tok\t4",
                       "alpha\tok\t5",
                       "alpha\t../project-sibling/file\t1",
                       "alpha\t" + outside.string() + "\t1",
                       "alpha\tsrc/../ok\t1",
                       "alpha\tlink\t1",
                       "alpha\talias/nested\t1",
                       "alpha\tpipe\t1",
                       "alpha\tsrc\t1",
                       "alpha\tbig\t1",
                       "alpha\tbinary\t1",
                       "alpha\tbad\t1",
                       "alpha\tok\t1\0suffix"s,
                       "alpha\tok\t1;\"\t\x1b",
                       "alpha\u202e\tok\t1",
                       "alpha\tok\xff\t1",
                       "alpha\r\tok\t1",
                       "alpha\tok\rhidden\t1",
                       "alpha\tok\t" + string(17000, '1')};
    string index = "alpha\tok\t1\n";
    for (const auto &row : bad)
        index += row + '\n';
    put(root / "tags", index);
    auto all = symbols(root, {}, nullptr);
    assert(all.error.empty() && all.items.size() == 1 && all.skipped == bad.size());
    assert(all.items.front().path == root / "ok" && all.items.front().snippet == "alpha");
    for (string file : vector<string>{"ok", outside, root / "link", root / "alias/nested", root / "missing",
                                      root / "pipe", root / "src/../ok", root / "src"})
        assert(!symbols(root, file, nullptr).error.empty());

    fs::create_directory_symlink(root, root.parent_path() / "linked");
    assert(!symbols(root.parent_path() / "linked", {}, nullptr).error.empty());
    fs::remove(root / "tags");
    fs::create_symlink(root / "ok", root / "tags");
    assert(!symbols(root, {}, nullptr).error.empty());
    fs::remove(root / "tags");
    assert(!mkfifo((root / "tags").c_str(), 0600));
    assert(!symbols(root, {}, nullptr).error.empty());
    fs::remove(root / "tags");
}

void limits(const fs::path &root) {
    assert(symbols(root, {}, nullptr).error.find("tags") != string::npos);
    put(root / "tags", "");
    fs::resize_file(root / "tags", 8 * 1024 * 1024 + 1);
    assert(!symbols(root, {}, nullptr).error.empty());
    string index, code;
    for (int n = 1; n <= 6001; ++n) {
        auto name = "item" + to_string(n);
        index += name + "\titems\t" + to_string(n) + "\n";
        code += name + "\n";
    }
    put(root / "tags", index);
    put(root / "items", code);
    g_autoptr(GCancellable) cancel = g_cancellable_new();
    g_cancellable_cancel(cancel);
    auto stopped = symbols(root, {}, cancel);
    assert(stopped.error == "Cancelled" && stopped.items.empty());
    g_cancellable_reset(cancel);
    auto all = symbols(root, {}, cancel);
    assert(all.error.empty() && all.capped && all.items.size() == 6000);
}
} // namespace

int main() {
    g_autofree char *dir = g_dir_make_tmp("temper-symbols-XXXXXX", nullptr);
    assert(dir);
    fs::path home = fs::canonical(dir), root = home / "project";
    fs::create_directories(root / "src");
    locations(root);
    invalid(root);
    limits(root);
    fs::remove_all(home);
}
