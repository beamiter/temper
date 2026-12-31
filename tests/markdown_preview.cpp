#include "markdown_preview.hpp"
#include "preview_outline.hpp"
#include <cassert>
#include <glib.h>

using namespace std;
using namespace temper::local;
using namespace temper::local::markdown;

namespace {
void structure() {
    assert(supported("notes.MD:2:1") && supported("readme.markdown") && supported("目录/a.mDx"));
    for (auto path : {"", ".md", "doc.md/file", "notes.md.bak", "readme.txt"})
        assert(!supported(path));
    auto b = parse("\xef\xbb\xbf# 前言 C#\r\n\r\nline one\nline two\n"
                   "  ## 标题 ##\n> first\n>\n> last\n"
                   "- [ ] todo\n+ [X] done\n* item\n12) ordered\n7. last\n* * *\n###no space");
    assert(b.size() == 11);
    assert(b[0].kind == Kind::Heading && b[0].text == "前言 C#" && b[0].level == 1 && b[0].first == 1);
    assert(b[1].kind == Kind::Paragraph && b[1].first == 3 && b[1].last == 4 &&
           b[1].text == "line one\nline two");
    assert(b[2].kind == Kind::Heading && b[2].level == 2 && b[2].text == "标题");
    assert(b[3].kind == Kind::Quote && b[3].text == "first\n\nlast" && b[3].last == 8);
    assert(b[4].kind == Kind::Task && !b[4].checked && b[4].text == "todo");
    assert(b[5].kind == Kind::Task && b[5].checked && b[5].text == "done");
    assert(b[6].kind == Kind::Bullet && b[6].text == "item");
    assert(b[7].kind == Kind::Ordered && b[7].info == "12)" && b[7].text == "ordered");
    assert(b[8].kind == Kind::Ordered && b[8].info == "7." && b[8].text == "last");
    assert(b[9].kind == Kind::Rule);
    assert(b[10].kind == Kind::Paragraph && b[10].text == "###no space" && b[10].last == 15);
}

void fences() {
    string doc = "\xef\xbb\xbf````python source.py\r\n\r\n  a  \r\n\tb\n```\n# hidden\n"
                 "~~~~\n```` not closed\n\n  `````  \n# Visible\n```inline```\n## Visible\n"
                 "~~~c++\n\n# also hidden\n";
    auto b = parse(doc);
    assert(b.size() == 5);
    assert(b[0].kind == Kind::Code && b[0].info == "python" && b[0].first == 1 && b[0].last == 10);
    assert(b[0].text == "\n  a  \n\tb\n```\n# hidden\n~~~~\n```` not closed\n");
    assert(b[2].kind == Kind::Paragraph);
    assert(b[4].kind == Kind::Code && b[4].info == "c++" && b[4].text == "\n# also hidden\n");
    assert(b[4].first == 14 && b[4].last == 16);
    auto outline = preview_outline("demo.md", doc);
    assert(outline.items.size() == 2);
    for (size_t i = 0; i < 2; ++i) {
        const auto &h = b[2 * i + 1];
        const auto &ref = outline.items[i];
        assert(h.kind == Kind::Heading && h.first == ref.line && h.last == ref.line && h.text == ref.label &&
               h.level == ref.level);
    }
    string tag;
    for (int i = 0; i < 26; ++i)
        tag += "中";
    auto empty = parse("~~~" + tag + "\n~~~\n");
    assert(empty.size() == 1 && empty[0].info == tag.substr(0, 72) && empty[0].text.empty());
}

void tables() {
    auto rows = parse("A | B | C\n:--- | ---: | :---:\n1|2|3\n|甲|乙|\n# Next | chapter\n");
    assert(rows.size() == 2 && rows[1].kind == Kind::Heading);
    const auto &table = rows[0];
    assert(table.kind == Kind::Table && table.first == 1 && table.last == 4);
    assert((table.rows == vector<vector<string>>{{"A", "B", "C"}, {"1", "2", "3"}, {"甲", "乙", ""}}));
    string wide = string(400000, '|') + "\n|---|---|\n|no|loss|";
    string uneven = "|x|y|\n|---|---|\n|extra|value|kept|";
    string tall = "|x|y|\n|---|---|";
    for (int i = 0; i < 129; ++i)
        tall += "\n|a|b|";
    for (const auto *raw : {&wide, &uneven, &tall}) {
        auto b = parse(*raw);
        assert(b.size() == 1 && b[0].kind == Kind::Code && b[0].rows.empty() && b[0].text == *raw);
    }
    string many;
    for (int i = 0; i < 5; ++i) {
        many += "|x|y|\n|---|---|\n";
        for (int r = 0; r < 127; ++r)
            many += "|left|right|\n";
        many += "\n";
    }
    auto blocks = parse(many);
    assert(blocks.size() == 5 && blocks[3].rows.size() == 128 && blocks[4].kind == Kind::Code);
}

void spans() {
    auto styled = runs("中**粗体** __B__ *斜体* ~~旧~~ `a < b`");
    assert(styled.size() == 10 && styled[0].style == Style::Plain && styled[0].text == "中");
    assert(styled[1].style == Style::Bold && styled[1].text == "粗体");
    assert(styled[3].style == Style::Bold && styled[3].text == "B");
    assert(styled[5].style == Style::Italic && styled[5].text == "斜体");
    assert(styled[7].style == Style::Strike && styled[7].text == "旧");
    assert(styled[9].style == Style::Code && styled[9].text == "a < b");
    string markup = "![picture](file:///tmp/__name__) [caption](https://example.invalid/a__b__c)\n"
                    "<Img name={window.x} alt=\"**literal**\" />\n<script>void(0)</script>\n"
                    "https://example.invalid/__a__\n**unclosed\nnot bold**";
    auto plain = runs(markup);
    assert(plain.size() == 1 && plain[0].style == Style::Plain && plain[0].text == markup);
    string many;
    for (int i = 0; i < 400; ++i)
        many += "**x** ";
    auto bound = runs(many);
    assert(bound.size() == 1 && bound[0].text == many);
}

void safety() {
    auto b = parse("# title\u202e\r\n```py\x1b\n\ttext\r!\x01\u200b\u2028\n```\n"
                   "|a|b|\n|---|---|\n|x|\x7f|");
    assert(b.size() == 3 && b[0].text == "title\\u{202E}");
    assert(b[1].info == "py\\u{001B}" && b[1].text == "\ttext\\u{000D}!\\u{0001}\\u{200B}\\u{2028}");
    assert(b[2].rows.at(1).at(1) == "\\u{007F}");
    assert(runs("\x01").at(0).text == "\\u{0001}");
    assert(parse("").empty() && parse("\r\n\t \n").empty());
    assert(parse(string("a\0b", 3)).empty() && parse("a\xff").empty());
    assert(parse(string(1024 * 1024 + 1, 'a')).empty());
    assert(parse(string(1024 * 1024, '\n')).empty());
    string many;
    for (int i = 0; i < 512; ++i)
        many += "# Title\n";
    auto tail = parse(many + "# remaining\nend\n");
    assert(tail.size() == 513 && tail.back().kind == Kind::Code && tail.back().first == 513 &&
           tail.back().last == 514 && tail.back().text == "# remaining\nend\n");
}
} // namespace

int main() {
    structure();
    fences();
    tables();
    spans();
    safety();
}
