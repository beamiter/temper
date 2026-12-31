#include "document_office.hpp"
#include <cassert>
#include <stdexcept>

using namespace temper::local::document;
namespace {
void invalid(std::string_view ext, const Parts &parts, unsigned page = 1) {
    try {
        publication(ext, parts, page);
        assert(false);
    } catch (const std::runtime_error &e) {
        assert(*e.what() && std::string_view(e.what()).find("private") == std::string_view::npos);
    }
}

void word() {
    const Parts parts{{"word/document.xml", R"(<w:document xmlns:w="urn:word"><w:body>
            <w:p><w:r><w:t>Harbor</w:t></w:r><w:r><w:t xml:space="preserve"> &amp; 松岛</w:t></w:r></w:p>
            <w:p/><w:p><w:instrText>ignored</w:instrText><w:t>07:00</w:t></w:p>
            </w:body></w:document>)"},
                      {"word/vbaProject.bin", "private macro"},
                      {"word/header1.xml", "<p><t>private header</t></p>"}};
    for (auto ext : {"docx", "docm", "dotx", "dotm"}) {
        auto page = publication(ext, parts, 2);
        assert(page.pages == 1 && page.number == 1 && !page.truncated && !page.image);
        assert(page.text == "Harbor & 松岛\n\n07:00");
    }
    assert(publication("dotm", parts, 1).label == "DOTM · text");
    invalid("doc", parts);
    invalid("docx", {});
    invalid("docm", {{"word/document.xml", "<private>"}});
    invalid("docx", {{"word/document.xml", "<!DOCTYPE p [<!ENTITY e 'private'>]><p><t>&e;</t></p>"}});
}

void slides() {
    Parts ppt{{"ppt/slides/slide1.xml", "<p><t>Last</t></p>"},
              {"ppt/slides/slide2.xml", "<p><t>private</t></p>"},
              {"ppt/slides/slide10.xml",
               R"(<s xmlns:a="urn:drawing"><a:p><a:r><a:t>First</a:t></a:r></a:p>
            <a:p><a:t>航线</a:t><a:t> A</a:t></a:p></s>)"},
              {"ppt/presentation.xml",
               R"(<doc xmlns:r="urn:rels"><sldId id="7" r:id="b"/>
            <sldId id="8" r:id="c"/><sldId id="9" r:id="a"/></doc>)"},
              {"ppt/_rels/presentation.xml.rels", R"(<Relationships>
            <Relationship Id="a" Target="slides/slide1.xml"/>
            <Relationship Id="b" Target="slides/slide10.xml"/>
            <Relationship Id="c" Target="slides/slide2.xml" TargetMode="External"/>
            </Relationships>)"}};
    for (auto ext : {"pptx", "pptm", "potx", "potm", "ppsx", "ppsm"}) {
        auto first = publication(ext, ppt, 3);
        assert(first.pages == 2 && first.number == 1 && first.text == "First\n航线 A");
        auto last = publication(ext, ppt, 2);
        assert(last.pages == 2 && last.number == 2 && last.text == "Last");
    }
    assert(publication("ppsm", ppt, 2).label == "PPSM · slide text");
    ppt["ppt/slides/slide1.xml"] = "<p>private";
    invalid("pptx", ppt, 2);
    invalid("pptx", {});
}

void open_document() {
    auto odt = publication("odt", {{"content.xml", R"(<doc xmlns:t="urn:text">
        <t:h>Ferries</t:h><t:p>Hello <t:span>world</t:span>!</t:p>
        <t:p><![CDATA[<example>]]></t:p><scripts><p>private</p></scripts></doc>)"}},
                           1);
    assert(odt.text == "Ferries\nHello world!\n<example>" && odt.label == "ODT · text");
    Parts odp{{"content.xml", R"(<doc xmlns:d="urn:drawing"><p>private</p>
        <d:page><p>start</p></d:page><d:page/><d:page><p>finish</p></d:page></doc>)"}};
    assert(publication("odp", odp, 0).text == "start");
    assert(publication("odp", odp, 2).text.empty());
    auto end = publication("odp", odp, 3);
    assert(end.pages == 3 && end.number == 3 && end.text == "finish");
    assert(publication("odp", odp, 4).text == "start");
    invalid("odp", {{"content.xml", "<doc/>"}});
    std::string many = "<doc>";
    for (int i = 0; i < 10001; ++i)
        many += "<page/>";
    invalid("odp", {{"content.xml", many + "</doc>"}});
}

void chapters() {
    Parts epub{{"META-INF/container.xml", R"(<container><rootfile full-path="OPS/book.opf"/></container>)"},
               {"OPS/book.opf", R"(<package><manifest>
            <item id="last" href="appendix.xhtml"/><item id="intro" href="first%20page.xhtml#start"/>
            <item id="other" href="https://example.invalid/empty.xhtml"/>
            </manifest><spine><itemref idref="intro"/><itemref idref="other"/><itemref idref="last"/></spine></package>)"},
               {"OPS/first page.xhtml",
                R"(<html xmlns="http://www.w3.org/1999/xhtml"><body>
            <h1>Start</h1><p>See <a href="https://example.invalid/">here</a><script>private</script>.</p>
            <blockquote><p>One</p><p>Two</p></blockquote></body></html>)"},
               {"OPS/appendix.xhtml", "<pre>A\n  B</pre>"},
               {"OPS/cover.xhtml", "<p>private</p>"}};
    auto first = publication("epub", epub, 1);
    assert(first.pages == 2 && first.number == 1 && first.label == "EPUB · text");
    assert(first.text == "Start\nSee here.\nOne\nTwo");
    assert(publication("epub", epub, 2).text == "A\n  B");
    epub["OPS/book.opf"] = "<package><spine><itemref idref='missing'/></spine></package>";
    auto fallback = publication("epub", epub, 1);
    assert(fallback.pages == 3 && fallback.text == first.text);
    invalid("epub", {});
}

void truncation() {
    constexpr size_t limit = 176 * 1024;
    auto text = [](const std::string &value) {
        return publication("docx", {{"word/document.xml", "<p><t>" + value + "</t></p>"}}, 1);
    };
    auto full = text(std::string(limit - 3, 'x') + "雪");
    assert(!full.truncated && full.text.size() == limit && full.text.ends_with("雪"));
    auto clipped = text(std::string(limit - 2, 'x') + "雪tail");
    assert(clipped.truncated && clipped.text == std::string(limit - 2, 'x'));
    auto boundary =
        publication("odt", {{"content.xml", "<doc><p>" + full.text + "</p><p>more</p></doc>"}}, 1);
    assert(boundary.truncated && boundary.text == full.text);
}
} // namespace

int main() {
    word();
    slides();
    open_document();
    chapters();
    truncation();
}
