#include "codex.hpp"
#include <cassert>
#include <string>
#include <utility>

using namespace temper::codex;
using namespace std;

namespace {
const string root = "/nonexistent/project";
Message row(string role, string text, vector<string> paths = {}) {
    return {"", "", std::move(role), std::move(text), std::move(paths), ""};
}

void history() {
    auto index = index_files(
        root,
        {row("user", "README.md and src/a.cpp:1:4"),
         row("change", "+ see not-part-of-the-index.txt", {"./src/a.cpp", "build/noext"}),
         row("tool", "log/ignored.rs", {"src/a.cpp:5"}),
         row("assistant", "[source](./src/a.cpp:09:3) then `src/a.cpp` and README.md.", {"src/a.cpp:7"})});
    assert(!index.truncated && index.files.size() == 3);
    auto &files = index.files;
    assert(files[0].path == "README.md" && files[1].path == "src/a.cpp" && files[2].path == "build/noext");
    assert((files[0].mentions == vector<Mention>{{0}, {3}}));
    assert((files[1].mentions == vector<Mention>{{0, 1, 4}, {1}, {2, 5}, {3, 9, 3}}));
    assert((files[2].mentions == vector<Mention>{{1}}));
    assert(location(files[1].mentions[1]).empty());
    assert(location(files[1].mentions[2]) == ":5");
    assert(location(files[1].mentions[3]) == ":9:3");
}

void prose() {
    auto question = index_files(root, {row("user", "See src/t.cc:7? src/x.cc:3?raw=1 查看 src/y.cc:4:1？")});
    assert(question.files.size() == 2 && question.files[1].path == "src/t.cc");
    assert(location(question.files[0].mentions[0]) == ":4:1");
    assert(location(question.files[1].mentions[0]) == ":7");
    auto index = index_files(
        root + "/",
        {row("assistant",
             "Check `./src//./文章 & 1.md:3:8`, [label.cpp](</nonexistent/project/two words.cc:09-12>) "
             "and (main.rs:55). See **README.md** or Makefile.\n"
             "```text\nsrc/foo.h:2:11: error\n```\n"
             "[not-a-local-file.py](https://host/test.md) https://example.com/src/foo.rs "
             "mailto:me@example.org ../outside.txt .git/HEAD /elsewhere/test.rs 3.14 v1.2.3")});
    auto &files = index.files;
    assert(files.size() == 6);
    assert(files[0].path == "src/foo.h" && location(files[0].mentions[0]) == ":2:11");
    assert(files[1].path == "Makefile" && files[2].path == "README.md");
    assert(files[3].path == "main.rs" && location(files[3].mentions[0]) == ":55");
    assert(files[4].path == "two words.cc" && location(files[4].mentions[0]) == ":9-12");
    assert(files[5].path == "src/文章 & 1.md" && location(files[5].mentions[0]) == ":3:8");
    auto mixed =
        index_files(root, {row("user", "看看：src/头文件.hpp:10，README.md。 [项目](src/文档.md:4 \"说明\") "
                                       "`git diff -- lib/diff.cc` `lib/ref.cpp`:12:7")});
    assert(mixed.files.size() == 5);
    assert(mixed.files[0].path == "lib/ref.cpp" && location(mixed.files[0].mentions.front()) == ":12:7");
    assert(mixed.files[1].path == "lib/diff.cc" && mixed.files[2].path == "src/文档.md");
    assert(mixed.files[3].path == "README.md" && mixed.files[4].path == "src/头文件.hpp");
}

void rejected() {
    for (const auto *project : {"/", ".", "relative", "/a/../b", "/a/.git/x", "/a\u2066b", "//$HOME/x"})
        assert(index_files(project, {row("user", "ok.cpp")}).files.empty());
    vector<string> paths = {"../escape",
                            "src/../test.rs",
                            "/nonexistent/project2/x",
                            root,
                            root + "/../outside",
                            "/etc/passwd",
                            "//host/share",
                            "C:\\src\\a",
                            "C:/src/a",
                            "file:///nonexistent/project/abc",
                            "https://host/src/a",
                            "data:text/plain,a",
                            "a/.git/HEAD",
                            ".git/config",
                            "foo/.Git/",
                            "foo/.git:4",
                            "dir/",
                            "dir/.",
                            "./",
                            "./-file",
                            "./~x",
                            "$HOME/x",
                            "-option",
                            "file?x",
                            "bad#L2",
                            "a\u202eb",
                            "a\u200bb",
                            "a\ufff9b",
                            "a\u034fb",
                            "a\u115fb",
                            "a\033[b",
                            "x\ny",
                            "x\ty",
                            "x\xff",
                            string("x\0z", 3),
                            "./ a.rs",
                            "x.rs :4",
                            string(2049, 'a'),
                            "unsafe<em>",
                            "x.md:0",
                            "x.cs:4:0",
                            "x.cs:1:2:3",
                            "x.cs:2147483648",
                            "x.cs:1-2",
                            "src/a.cpp:9-2",
                            "src/a.cpp:4-5:3",
                            "src/a.cpp:4:1-2",
                            "src/a.cpp:2-4294967296",
                            "src/a.cpp(1,2):3-4"};
    assert(index_files(root, {row("change", "", paths)}).files.empty());
    auto valid = index_files(root, {row("change", "", {string(2048, 'a'), ".gitignore", "./a.md:1-1"})});
    assert(valid.files.size() == 3 && location(valid.files[0].mentions[0]) == ":1-1");
    assert(index_files("/" + string(4093, 'a'), {row("change", "", {"a:1"})}).files.empty());
}

void limits() {
    vector<string> paths;
    for (int i = 0; i < 257; ++i)
        paths.push_back("x" + to_string(i) + ".rs");
    auto index = index_files(root, {row("user", "x256.rs:8"), row("change", "", paths)});
    assert(index.truncated && index.files.size() == 256);
    assert(index.files.front().path == "x256.rs" && index.files.back().path == "x1.rs");
    assert((index.files.front().mentions == vector<Mention>{{0, 8}, {1}}));
    index = index_files(root, {row("user", string(1024 * 1024, '[')), row("change", "", {"kept"})});
    assert(index.truncated && index.files.size() == 1 && index.files[0].path == "kept");
    vector<Message> rows(5000, row("assistant", "same.txt"));
    index = index_files(root, rows);
    assert(index.truncated && index.files.size() == 1 && index.files[0].mentions.size() == 4096);
    assert(index.files[0].mentions.back().message == 4999);
    paths.resize(128);
    rows.assign(257, row("change", "", paths));
    index = index_files(root, rows);
    assert(index.truncated && index.files.size() == 128 && index.files[0].mentions.size() == 256);
}
} // namespace

int main() {
    history();
    prose();
    rejected();
    limits();
}
