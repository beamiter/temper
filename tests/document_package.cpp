#include "document_office.hpp"
#include <archive.h>
#include <archive_entry.h>
#include <cassert>
#include <clocale>
#include <stdexcept>

using namespace std;
using namespace temper::local::document;

namespace {
constexpr size_t mib = 1024 * 1024;

// All fixtures are generated and consumed in memory.
struct Member {
    const char *name;
    string_view data;
    bool link = false;
};

string package(initializer_list<Member> files, bool stored = false) {
    unique_ptr<archive, decltype(&archive_write_free)> zip(archive_write_new(), archive_write_free);
    auto *writer = zip.get();
    assert(archive_write_set_format_zip(writer) == ARCHIVE_OK);
    assert(archive_write_set_options(writer, stored ? "zip:compression=store" : "zip:compression=deflate") ==
           ARCHIVE_OK);
    assert(archive_write_set_bytes_per_block(writer, 0) == ARCHIVE_OK);
    string result(mib, 0);
    size_t written = 0;
    assert(archive_write_open_memory(writer, result.data(), result.size(), &written) == ARCHIVE_OK);
    for (const auto &[name, data, link] : files) {
        unique_ptr<archive_entry, decltype(&archive_entry_free)> item(archive_entry_new(),
                                                                      archive_entry_free);
        archive_entry_set_pathname(item.get(), name);
        archive_entry_set_filetype(item.get(), link ? AE_IFLNK : AE_IFREG);
        archive_entry_set_size(item.get(), data.size());
        if (link)
            archive_entry_set_symlink(item.get(), "not-read");
        assert(archive_write_header(writer, item.get()) == ARCHIVE_OK);
        if (!data.empty())
            assert(archive_write_data(writer, data.data(), data.size()) == la_ssize_t(data.size()));
        assert(archive_write_finish_entry(writer) == ARCHIVE_OK);
    }
    assert(archive_write_close(writer) == ARCHIVE_OK);
    result.resize(written);
    return result;
}

void reject(auto operation) {
    try {
        operation();
        assert(false);
    } catch (const runtime_error &e) {
        assert(string_view(e.what()).find("private") == string_view::npos);
    }
}

void archives() {
    // A real UTF-8 ZIP entry must also work for callers using the C locale.
    setlocale(LC_CTYPE, "C.UTF-8");
    auto archive = package({{"[Content_Types].xml", "<Types/>"},
                            {"xl/_rels/workbook.xml.rels", "<Relationships/>"},
                            {"OPS/package.opf", "<package/>"},
                            {"OPS/one.xhtml", "<html/>"},
                            {"OPS/two.HTML", "<html/>"},
                            {"OPS/three.htm", "<html/>"},
                            {"章节/第二章.xhtml", "<html/>"},
                            {"xl/media/image.png", "ignored"},
                            {"xl/vbaProject.bin", "ignored"}});
    setlocale(LC_CTYPE, "C");
    auto parts = unpack(archive);
    assert(string_view(setlocale(LC_CTYPE, nullptr)) == "C");
    assert(parts.names().size() == 7 && parts.at("OPS/package.opf") == "<package/>");
    assert(parts.at("xl/_rels/workbook.xml.rels") == "<Relationships/>");
    assert(parts.at("章节/第二章.xhtml") == "<html/>");
    assert(parts.at("OPS/two.HTML") == "<html/>");
    auto book = unpack(package({{"z.xhtml", "<p>First</p>"}, {"a.xhtml", "<p>Last</p>"}}));
    assert(publication("epub", book, 1).text == "First");
    assert(publication("epub", book, 2).text == "Last");
    reject([&] { xml(parts, "private.xml"); });
    reject([&] { unpack(archive.substr(0, archive.size() / 2)); });
    reject([] { unpack("private"); });
    reject([] { unpack(string(64 * mib + 1, 'a')); });
    reject([] { unpack(package({{"private.xml", "a"}, {"private.xml", "b"}})); });
    for (auto *name : {"/private.xml", "a/../private.xml", "https://example.invalid/private.xml",
                       "a//private.xml", "./private.xml"})
        reject([&] { unpack(package({{name, "<doc/>"}})); });
    reject([] { unpack(package({{"private.xml", "", true}})); });

    auto stored = package({{"content.xml", "<private/>"}}, true);
    assert(unpack(stored).at("content.xml") == "<private/>");
    stored.at(stored.find("private")) = 'X';
    reject([&] { unpack(stored); });

    string large(8 * mib, 'x');
    auto full = package(
        {{"a.xml", large}, {"b.xml", large}, {"c.xml", large}, {"d.xml", large}, {"video.mp4", large}});
    assert(unpack(full).names().size() == 4);
    reject([&] {
        unpack(package(
            {{"a.xml", large}, {"b.xml", large}, {"c.xml", large}, {"d.xml", large}, {"e.xml", "!"}}));
    });
    large += 'x';
    reject([&] { unpack(package({{"private.xml", large}})); });
}

Xml parse(const string &text) {
    return xml({{"document.xml", text}}, "document.xml");
}

void markup() {
    auto doc = parse("\xef\xbb\xbf"
                     R"(<?xml version="1.0" encoding="utf-8"?>
<w:document xmlns:w="urn:example" w:id="a&amp;b" name="位置">
<w:p>one <w:r>two &amp; &#x4E2D;</w:r> three<![CDATA[<四>]]><!--ignored--></w:p></w:document>)");
    auto *root = xmlDocGetRootElement(doc.get());
    assert(tag(root) == "document" && attr(root, "id") == "a&b" && attr(root, "name") == "位置");
    assert(attr(root, "w:id").empty() && attr(root, "missing").empty());
    vector<string> order;
    visit(root, [&](xmlNode *n) {
        order.emplace_back(tag(n));
        if (tag(n) == "p")
            assert(content(n) == "one two & 中 three<四>");
    });
    assert((order == vector<string>{"document", "p", "r"}));
    assert(tag(nullptr).empty() && attr(nullptr, "id").empty() && content(nullptr).empty());
    assert(parse("<!DOCTYPE html><html><p>EPUB</p></html>"));
    for (const char *bad :
         {"", "<private>", "<x>&unknown;</x>", "<x>\xff</x>",
          "<?xml version='1.0' encoding='ISO-8859-1'?><private/>", "<!DOCTYPE x [<!ELEMENT x ANY>]><x/>",
          "<!DOCTYPE x SYSTEM 'urn:private'><x/>", "<!DOCTYPE x [<!ENTITY p 'private'>]><x>&p;</x>",
          "<!DOCTYPE x [<!ENTITY p SYSTEM 'urn:private'>]><x>&p;</x>"})
        reject([&] { parse(bad); });
    reject([] { parse(string("<x>\0</x>", 8)); });
    reject([] { parse(string(8 * mib, ' ') + "<x/>"); });
    auto nested = [](int depth) {
        string text;
        for (int i = 0; i < depth; ++i)
            text += "<a>";
        for (int i = 0; i < depth; ++i)
            text += "</a>";
        return text;
    };
    assert(parse(nested(128)));
    reject([&] { parse(nested(129)); });
    string dense = "<root>";
    for (int i = 0; i < 500000; ++i)
        dense += "<p/>";
    reject([&] { parse(dense + "</root>"); });
}
} // namespace

int main() {
    archives();
    markup();
}
