#include "document_office.hpp"
#include <cassert>
#include <stdexcept>

using namespace temper::local::document;

int main() {
    Parts slides{{"ppt/slides/slide10.xml", "a"},
                 {"ppt/slides/slide2.xml", "b"},
                 {"ppt/slides/slide01.xml", "c"},
                 {"ppt/slides/slideZ.xml", "x"}};
    auto p = ordered(slides, "pptx");
    assert(p.size() == 3 && p[0].path.ends_with("01.xml") && p[1].path.ends_with("2.xml"));
    slides["ppt/presentation.xml"] =
        R"(<p xmlns:r="urn:rels"><sldId id="1" r:id="ten"/><sldId r:id="ext"/>
                    <sldId r:id="one" id="10"/><sldId id="two"/></p>)";
    slides["ppt/_rels/presentation.xml.rels"] = R"(<rels>
        <Relationship Id="one" Target="/ppt/slides/slide01.xml"/>
        <Relationship Id="two" Target="slides/slide2.xml"/>
        <Relationship Id="ext" TargetMode="External" Target="slides/slide2.xml"/>
        <Relationship Id="ten" Target="slides/sub/../slide10.xml"/>
        </rels>)";
    p = ordered(slides, "pptx");
    assert(p.size() == 2 && p[0].path.ends_with("10.xml") && p[1].path.ends_with("01.xml"));

    Parts epub{{"book/Last Page.xhtml", "a"}, {"book/First.HTML", "b"}, {"book/Skipped.htm", "c"}};
    auto archive_order = ordered(epub, "epub");
    assert(archive_order.size() == 3 && archive_order[0].path == "book/Last Page.xhtml" &&
           archive_order[1].path == "book/First.HTML");
    epub["META-INF/container.xml"] = R"(<c><rootfile full-path="book/OEBPS/file.opf"/></c>)";
    epub["book/OEBPS/file.opf"] = R"(<o><manifest>
        <item id="a" href="../Last%20Page.xhtml#notes"/>
        <item id="b" href="/book/First.HTML"/>
        <item id="z" href="../../../book/Skipped.htm"/>
        <item id="u" href="https://example.invalid/book/Skipped.htm"/>
        </manifest><spine>
        <itemref idref="u"/><itemref idref="z"/><itemref idref="b"/><itemref idref="a"/>
        </spine></o>)";
    p = ordered(epub, "epub");
    assert(p.size() == 2 && p.front().path == "book/First.HTML" && p.back().path == "book/Last Page.xhtml");

    Parts sheets{{"xl/worksheets/sheet1.xml", "x"}, {"xl/worksheets/sheet2.xml", "y"}};
    sheets["xl/workbook.xml"] =
        R"(<w xmlns:r="urn:relationships"><sheet name="早班车 &amp; 船" r:id="next"/></w>)";
    sheets["xl/_rels/workbook.xml.rels"] =
        R"(<rels><Relationship Target="worksheets/sheet2.xml" Id="next"/></rels>)";
    p = ordered(sheets, "xlsx");
    assert(p.size() == 1 && p[0].path.ends_with("2.xml") && p[0].name == "早班车 & 船");
    sheets["xl/workbook.xml"] =
        R"(<w xmlns:r="urn:relationships"><sheet r:id="next"/><sheet r:id="next"/></w>)";
    try {
        ordered(sheets, "xlsx");
        assert(false);
    } catch (const std::runtime_error &) {
    }
}
