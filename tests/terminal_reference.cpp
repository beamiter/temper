#include "terminal_reference.hpp"
#include <cassert>
#include <glib.h>
#include <string>

using namespace std;
using namespace temper;

int main() {
    // Check the complete hit, not just the parser. A partial match exposes the wrong path.
    auto *pattern =
        g_regex_new(terminal_reference_pattern, G_REGEX_MULTILINE, G_REGEX_MATCH_DEFAULT, nullptr);
    assert(pattern);
    auto check = [pattern](const string &hit, const string &path, const string &suffix = "", int line = 0,
                           int column = 0, bool outside = false) {
        string text = "See (" + hit + ") here";
        GMatchInfo *info = nullptr;
        assert(g_regex_match(pattern, text.c_str(), G_REGEX_MATCH_DEFAULT, &info));
        auto *token = g_match_info_fetch(info, 0);
        assert(token == hit);
        auto ref = terminal_reference(token);
        assert(ref && ref->path == path && ref->suffix == suffix && ref->line == line &&
               ref->column == column && ref->outside_quotes == outside);
        g_free(token);
        g_match_info_free(info);
    };
    check("README.md:02", "README.md", ":02", 2);
    check("report.json:2:3", "report.json", ":2:3", 2, 3);
    check("文档.MD", "文档.MD");
    for (auto name :
         {"Makefile", "Dockerfile", "README", "LICENSE", "Cargo.lock", ".gitignore", ".editorconfig"})
        check(name, name);
    check("\"./Weekday flights.csv\"", "./Weekday flights.csv");
    check("'Weekly flights.csv:2'", "Weekly flights.csv", ":2", 2);
    check("“./行程 航班.csv”:02", "./行程 航班.csv", ":02", 2, 0, true);
    check("`src/a b.py`#L2-L9", "src/a b.py", "#L2-L9", 2, 0, true);
    check("\"Weekday flights.py\", line 8", "Weekday flights.py", ", line 8", 8, 0, true);
    check("src/lib.cpp:3:4:", "src/lib.cpp", ":3:4", 3, 4);
    check("./flights.csv#L2", "./flights.csv", "#L2", 2);
    assert(terminal_reference("./flights.csv#L2-L9")->last == 9);
    assert(terminal_reference("./flights.csv:2-3")->last == 3);
    check("/tmp/test", "/tmp/test");
    check("~/file", "~/file");
    for (auto raw : {"README.md:0",
                     "./app.rs:2147483648",
                     "README.md:2:0",
                     "README.md:2:abc",
                     "./log#L3-L1",
                     "./a.md#L0",
                     "example.com:80",
                     "127.0.0.1:80",
                     ".md",
                     "1.23",
                     "$HOME/src/a.md",
                     "C:\\file.md",
                     "https://host/a.md",
                     "file:///a.md",
                     "mailto:foo.md",
                     "user@host:a.md",
                     "//host/file",
                     "Text with spaces.md",
                     "\"./unterminated name.md",
                     "'./bad.md'fake",
                     "\"./a\nb.md\"",
                     "'./a\u202eb.md'",
                     "'./a:2':3",
                     "README.md:"})
        assert(!terminal_reference(raw));
    assert(!terminal_reference(string(4096, 's') + ".md"));
    for (auto text :
         {"$HOME/src/App.tsx", "mailto:README.md", "username@host.org:App.tsx", "user@README.md",
          "ssh://host/src/App.tsx", "\"./unclosed reference README.md", "\"$HOME/a README.md\""}) {
        GMatchInfo *info = nullptr;
        g_regex_match(pattern, text, G_REGEX_MATCH_DEFAULT, &info);
        while (g_match_info_matches(info)) {
            auto *token = g_match_info_fetch(info, 0);
            assert(!terminal_reference(token));
            g_free(token);
            g_match_info_next(info, nullptr);
        }
        g_match_info_free(info);
    }
    g_regex_unref(pattern);
}
