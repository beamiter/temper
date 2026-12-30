#include "vim_related.hpp"
#include <algorithm>
#include <cassert>

namespace {
using namespace std;
using namespace temper::project_search;

Results files(initializer_list<string> names) {
    Results out;
    for (const auto &path : names)
        out.items.push_back({"/project/" + path, 0, {}});
    return out;
}

void pairing() {
    auto index = files({"include/ui/socket.h", "src/net/socket.cpp", "docs/net/socket.md",
                        "tests/net/socket_test.cpp", "include/net/socket.hpp", "src/net/socket.h",
                        "src/net/socket_test.cpp", "src/net/socket_test.cpp", "src/net/socket_pool.cpp"});
    auto related = related_files("/project/", "/project/src/net/socket.cpp", index);
    assert(!related.capped && related.error.empty() && !related.skipped && related.items.size() == 6);
    auto verify = [&](size_t n, const string &path, const string &label) {
        const auto &item = related.items.at(n);
        assert(!item.line && !item.column && item.path == "/project/" + path && item.snippet == label);
    };
    verify(0, "src/net/socket.h", "Header");
    verify(1, "include/net/socket.hpp", "Header");
    verify(2, "src/net/socket_test.cpp", "Test");
    verify(3, "tests/net/socket_test.cpp", "Test");
    verify(4, "docs/net/socket.md", "Documentation");
    verify(5, "include/ui/socket.h", "Header");
    for (auto name :
         {"src/net/socket.h", "include/net/socket.hpp", "tests/net/socket_test.cpp", "docs/net/socket.md"}) {
        auto reverse = related_files("/project", "/project/" + string(name), index);
        assert(reverse.items.front().path == "/project/src/net/socket.cpp" &&
               reverse.items.front().snippet == "Source");
    }
}

void names() {
    for (auto path : {"tests/Foo.py", "spec/foo.ts", "__tests__/foo.jsx", "test_Foo.py", "foo_test.go",
                      "foo.test.ts", "foo.spec.js", "foo-spec.tsx", "FooTest.java", "TestFoo.java",
                      "FooTests.cs", "FooSpec.kt", "FOO_TEST.CPP"}) {
        auto results = related_files("/project", "/project/foo.ts", files({path}));
        assert(results.items.size() == 1 && results.items[0].snippet == "Test");
    }
    auto unicode =
        related_files("/project", "/project/Ångström猫.py", files({"test_ångström猫.py", "Ångström猫.md"}));
    assert(unicode.items.size() == 2 && unicode.items.front().snippet == "Test");
    auto hidden = related_files("/project", "/project/.config/代码.rs", files({".config/代码.toml"}));
    assert(hidden.items.size() == 1 && hidden.items.front().snippet == "Related");
    assert(related_files("/project", "/project/con.rs", files({"contest.rs", "context.md", "con.rs"}))
               .items.empty());
}

void invalid() {
    auto index = files({"../foo.cpp", "./foo.cpp", "lib/../foo.cpp", "bad//foo.cpp", "lib/.git/foo.cpp",
                        "bad\u202e/foo.cpp", "bad\n/foo.cpp", "bad\xff/foo.cpp", string("bad\0/foo.cpp", 12),
                        "foo.cpp/"});
    index.items.push_back({"foo.cpp", 0, {}});
    index.items.push_back({"/project-old/foo.cpp", 0, {}});
    index.items.push_back({"/project/foo.cpp", 1, {}});
    index.items.push_back({"/project/foo.cpp", 0, "not an index"});
    index.skipped = 2;
    index.capped = true;
    auto r = related_files("/project", "/project/foo.h", index);
    assert(r.items.empty() && r.error.empty() && r.capped && r.skipped == index.items.size() + 2);
    for (auto current : {"", "/project", "/project/", "foo.cpp", "/project2/foo.cpp", "/project/../foo.cpp",
                         "/project/.git/foo.cpp", "/project/foo\n.cpp"})
        assert(!related_files("/project", current, index).error.empty());
    assert(!related_files("project", "/project/foo.cpp", index).error.empty());
    index.error = "Index failed";
    assert(related_files("/project", "/project/foo.cpp", index).error == index.error);
}

void cap() {
    Results index;
    for (int i = 0; i < 500; ++i)
        index.items.push_back({"/project/mod" + to_string(i) + "/a.md", 0, {}});
    auto run = [&] { return related_files("/project", "/project/a.cpp", index); };
    auto first = run();
    assert(first.items.size() == 500 && !first.capped);
    index.items.push_back({"/project/a.h", 0, {}});
    auto late = run();
    assert(late.capped && late.items.size() == 500 && late.items.front().path == "/project/a.h");
    reverse(index.items.begin(), index.items.end());
    auto early = run();
    assert(early.capped && early.items.size() == 500);
    for (size_t i = 0; i < 500; ++i)
        assert(early.items[i].path == late.items[i].path);
}
} // namespace

int main() {
    pairing();
    names();
    invalid();
    cap();
}
