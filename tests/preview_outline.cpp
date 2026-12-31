#include "preview_outline.hpp"
#include <cassert>
#include <iostream>
#include <string>
#include <vector>

using namespace std;
using namespace temper::local;

static void check(string name, string text, vector<OutlineItem> expected) {
    auto got = preview_outline(name, text);
    if (got.items != expected || got.truncated) {
        cerr << "Unexpected outline for " << name << "\n";
        for (const auto &item : got.items)
            cerr << item.line << " " << item.level << " " << item.label << "\n";
    }
    assert(got.items == expected && !got.truncated);
}

int main() {
    assert(preview_language_hint("/tree:a/示例.py:12:1") == "示例.py");
    assert(preview_language_hint("actual:notes.md") == "actual:notes.md");
    assert(!preview_can_highlight(""));
    assert(preview_can_highlight(string(4096, 'x') + "\n" + string(4096, 'x')));
    assert(!preview_can_highlight("line\n" + string(4097, 'x')));
    assert(preview_can_highlight(string(256 * 1024, '\n')));
    assert(!preview_can_highlight(string(256 * 1024 + 1, '\n')));
    check("目录/说明.MD:10:3",
          "# 前言 C#\r\n\t\r\n   \t\r\n  \r\n\r\n"
          "  ~~~~rust\r\n~~~\r\n# hidden\r\n```\r\n# still hidden\r\n"
          "~~~~ comment\r\n# hidden\r\n ~~~~~  \r\n"
          "  ## 小节 ##\r\n\t# indented\n    ## indented\n#missing space\n"
          "####### not a heading\n### 小节\n```ts\n# skipped\n```\n"
          "###### 最后\n```\n# unclosed",
          {{1, 1, "前言 C#"}, {14, 2, "小节"}, {19, 3, "小节"}, {23, 6, "最后"}});
    check("text.mdx", "\t\n\r\n \t \n\r\r\n    \r\n\t\t\n", {});
    check("notes.md", "\xef\xbb\xbf# 标题\n## 下一行\n", {{1, 1, "标题"}, {2, 2, "下一行"}});
    check("notes.md", "\xef\xbb\xbf```sh\r\n# ignored\r\n```\r\n# 正文\r\n", {{4, 1, "正文"}});
    check("notes.md", "```inline```\n# First\n~~~`syntax`\n# ignored\n~~~\n## Last\n",
          {{2, 1, "First"}, {6, 2, "Last"}});
    check("design.markdown", "# \n#  #\n# 设计\t文档\n# hidden\u202Etitle\n# hidden\x01\n",
          {{2, 1, "#"}, {3, 1, "设计 文档"}});
    check("notes.txt", "# heading\nclass Hidden:", {});
    check("file.py", "", {});
    check("main.py",
          "class 车站:\n    async def 查询(self):\n        def nested():\n"
          "    # def comment()\n\ndef foo_2(): pass",
          {{1, 1, "class 车站"}, {2, 2, "def 查询"}, {6, 1, "def foo_2"}});
    check("api.tsx",
          "export default async function List() {}\nexport interface Schedule {}\n"
          "declare type Time = string",
          {{1, 1, "function List"}, {2, 1, "interface Schedule"}, {3, 1, "type Time"}});
    check("ui.mjs", "export class View {}", {{1, 1, "class View"}});
    check("lib.rs", "pub(crate) async unsafe fn run() {}\npub struct Data;\nimpl<T> Report<T> {}",
          {{1, 1, "fn run"}, {2, 1, "struct Data"}, {3, 1, "impl Report"}});
    check("main.go", "type Job interface {}\nfunc (j *Job) Wait() {}\n    func local() {}",
          {{1, 1, "type Job"}, {2, 1, "func Wait"}});
    check("main.cpp",
          "enum class Color {};\nstruct Text {};\nstatic int App::run() { return 1; }\n"
          "if (ok) {\n    log(a);\n    return run();\nint f();\nint sum(int a)\n",
          {{1, 1, "enum Color"}, {2, 1, "struct Text"}, {3, 1, "App::run()"}});
    check("code.c", "int main(void) {", {{1, 1, "main()"}});
    check("Foo.java", "public final class Foo {", {{1, 1, "class Foo"}});
    check("api.kt", "internal fun build()", {{1, 1, "fun build"}});
    check("foo.rb", "module Example\n  def run", {{1, 1, "module Example"}, {2, 2, "def run"}});
    check("view.swift", "public protocol Screen {}", {{1, 1, "protocol Screen"}});
    check("lib.zig", "pub fn start() void {}", {{1, 1, "fn start"}});
    check("a.proto", "service Trips {\n  rpc List() returns (Items);\n}\nmessage Items {}",
          {{1, 1, "service Trips"}, {2, 2, "rpc List"}, {4, 1, "message Items"}});
    check("a.toml", "[profile]\n[[routes]]", {{1, 1, "[profile]"}, {2, 2, "[[routes]]"}});
    check("a.yaml", "# title: value\nfirst:\n  child:\n- list:\nnew.host: demo",
          {{2, 1, "first"}, {5, 1, "new.host"}});

    string title;
    for (int i = 0; i < 79; ++i)
        title += "图";
    check("a.md", "# " + title + "🚉" + string(50000, 'x'), {{1, 1, title + "🚉"}});
    check("a.py", "def huge(" + string(2048, 'x') + ")\ndef good():", {{2, 1, "def good"}});
    check("test.md", string("# test\0x", 8), {});
    check("test.md", "# broken\xff", {});
    check("test.md", "# title\n" + string(1024 * 1024, ' '), {});
    string many;
    for (int i = 0; i < 160; ++i)
        many += "# repeat\n";
    auto exact = preview_outline("notes.md", many);
    assert(exact.items.size() == 160 && exact.items.back().line == 160 && !exact.truncated);
    auto extra = preview_outline("notes.md", many + "# omitted");
    assert(extra.truncated && extra.items == exact.items);
}
