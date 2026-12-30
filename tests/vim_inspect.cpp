#include "vim_inspect.hpp"
#include <cassert>
#include <string>

using namespace std;
using namespace temper::vim;
namespace {
using Kind = InspectKind;
using Indices = vector<size_t>;
const string root = "/repo";

void prefixes() {
    for (auto input : {"", "@foo", "./[test", "[[git", " [error", "#warning"}) {
        auto parsed = inspect_query(input);
        if (string_view(input).starts_with('['))
            assert(parsed.kind == Kind::Issues && parsed.filter == "[git");
        else
            assert(parsed.kind == Kind::None && parsed.source == Source::None);
    }
    for (auto input : {"[", "[   "}) {
        auto parsed = inspect_query(input);
        assert(parsed.kind == Kind::Issues && parsed.source == Source::FileIssues && parsed.filter.empty());
    }
    for (auto token : {"error_code", "testsuite", "gitlab", "symbolic", "warn:error", "other text"}) {
        auto parsed = inspect_query("["s + token);
        assert(parsed.kind == Kind::Issues && parsed.source == Source::FileIssues && parsed.filter == token);
    }
    auto verify = [](string token, Kind kind, Source source) {
        auto exact = inspect_query("[" + token);
        assert(exact.kind == kind && exact.source == source && exact.filter.empty() && *exact.name);
        auto words = inspect_query("[  " + token + "\t Login  查询  ");
        assert(words.kind == kind && words.source == source && words.filter == "Login  查询");
    };
    for (auto word : {"error", "Errors"})
        verify(word, Kind::Errors, Source::FileIssues);
    for (auto word : {"warn", "WARNING", "warnings"})
        verify(word, Kind::Warnings, Source::FileIssues);
    for (auto word : {"test", "Tests"})
        verify(word, Kind::Tests, Source::Document);
    for (auto word : {"symbol", "Symbols"})
        verify(word, Kind::Symbols, Source::Document);
    verify("git", Kind::Git, Source::GitHunks);
}

void diagnostics() {
    auto rows = decode_choices(27, "1\t1\t1\t/repo/tests/login.py\tE  Missing import"
                                   "\t2\t1\t/repo/tests/login.py\tW  Error budget low"
                                   "\t3\t1\t/repo/tests/login.py\tError in prose"
                                   "\t4\t1\t/repo/tests/login.py\te  Wrong Name"
                                   "\t5\t1\t/repo/tests/login.py\tw  Wrong type"
                                   "\t6\t1\t/repo/tests/login.py\tE not a prefix"
                                   "\t7\t1\t/repo/tests/login.py\tE  "
                                   "\t8\t1\t/repo/tests/login.py\tI  warning");
    auto find = [&](string_view query) { return inspect_matches(rows, root, inspect_query(query)); };
    assert(find("[errors") == Indices({0, 3, 6}));
    assert(find("[error IMPORT missing") == Indices{0});
    assert(find("[error login").empty());
    assert(find("[warning") == Indices({1, 4}));
    assert(find("[WARN error") == Indices{1});
    assert(find("[warnings type") == Indices{4});
    assert(find("[wrong") == Indices({3, 4}));
    assert(find("[").size() == 8 && rows.capped && !rows.skipped);
    auto &row = rows.items[find("[error name").at(0)];
    assert(row.snapshot == 27 && row.slot == 4 && row.line == 4 && row.text == "e  Wrong Name");
    rows.error = "Expired";
    assert(find("[").empty());
}

void symbols() {
    Choices rows;
    for (auto name : {"login", "test_login", "TestLogin", "testPayment", "auth::login_test",
                      "AccountTest::helper", "contest", "Testimony", "LoginTests", "测试.Test注册",
                      "测试.test_注册", "latest", "testing", "AUTH_TEST", "testStraße", "test9"})
        rows.items.push_back({root + "/tests/login.cpp", name, 1, 1});
    auto find = [&](string_view query) { return inspect_matches(rows, root, inspect_query(query)); };
    assert(find("[symbol").size() == rows.items.size());
    assert(find("[symbol login") == Indices({0, 1, 2, 4, 8}));
    assert(find("[test login") == Indices({1, 2, 4, 8}));
    assert(find("[tests") == Indices({1, 2, 3, 4, 8, 9, 10, 13, 14, 15}));
    assert(find("[test STRASSE") == Indices{14});
    assert(find("[symbols 注册") == Indices({9, 10}));
    assert(find("[test 注册") == Indices({9, 10}));
    assert(find("[test helper").empty());
    assert(find("[test contest").empty());
    assert(find("@").empty());
    Choices hunks{{{"/repo/test.cpp", "@@ -1,2 +1,2 @@ -first", 1, 1},
                   {"/repo/test.cpp", "@@ -8,2 +8,2 @@ +second", 8, 1}}};
    assert(inspect_matches(hunks, root, inspect_query("[git SECOND")) == Indices{1});
    assert(inspect_matches(hunks, root, inspect_query("[git")) == Indices({0, 1}));
}
} // namespace
int main() {
    prefixes();
    diagnostics();
    symbols();
}
