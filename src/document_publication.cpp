#include "document_office.hpp"
#include <stdexcept>

namespace temper::local::document {
namespace {
using std::string_view;
constexpr size_t text_limit = 176 * 1024, page_limit = 10000;
constexpr auto invalid = "Unsupported, damaged or oversized document.";

void select_page(Page &result, size_t count, unsigned requested) {
    if (!count || count > page_limit)
        throw std::runtime_error(invalid);
    result.pages = unsigned(count);
    result.number = requested && requested <= count ? requested : 1;
}

struct Text {
    Page &result;
    bool runs; // Word and PowerPoint store display text in individual <t> runs.
    bool started = false;

    void append(string_view s) {
        size_t room = text_limit - result.text.size();
        if (s.size() > room) {
            while (room && (s[room] & 0xc0) == 0x80)
                --room;
            s = s.substr(0, room);
            result.truncated = true;
        }
        result.text += s;
    }

    // Visit each text node once. A blockquote can itself contain paragraphs;
    // collecting the full subtree of every block would repeat their contents.
    void read(const xmlNode *node, bool inside = false) {
        auto name = tag(node);
        if (name == "head" || name == "script" || name == "scripts" || name == "style" || name == "object" ||
            name == "binary-data" || name == "iframe" || name == "template")
            return;
        bool heading =
            name == "h" || (name.size() == 2 && name[0] == 'h' && name[1] >= '1' && name[1] <= '6');
        if (name == "p" || (!runs && (heading || name == "pre" || name == "blockquote"))) {
            if (started && (!inside || (!result.text.empty() && !result.text.ends_with('\n'))))
                append("\n");
            started = inside = true;
        }
        for (auto *part = node->children; part && !result.truncated; part = part->next) {
            if (part->type == XML_ELEMENT_NODE)
                read(part, inside);
            else if (inside && (!runs || name == "t") && part->content &&
                     (part->type == XML_TEXT_NODE || part->type == XML_CDATA_SECTION_NODE))
                append(reinterpret_cast<const char *>(part->content));
        }
    }
};
} // namespace

Page publication(std::string_view ext, const Parts &parts, unsigned page) {
    const bool word = ext == "docx" || ext == "docm" || ext == "dotx" || ext == "dotm";
    const bool slides =
        ext == "pptx" || ext == "pptm" || ext == "potx" || ext == "potm" || ext == "ppsx" || ext == "ppsm";
    Page result;
    std::string path;
    if (slides || ext == "epub") {
        auto pages = ordered(parts, slides ? "pptx" : "epub");
        select_page(result, pages.size(), page);
        path = pages[result.number - 1].path;
    } else if (word)
        path = "word/document.xml";
    else if (ext == "odt" || ext == "odp")
        path = "content.xml";
    else
        throw std::runtime_error(invalid);

    auto doc = xml(parts, path);
    auto *root = xmlDocGetRootElement(doc.get());
    if (!root)
        throw std::runtime_error(invalid);
    if (ext == "odp") {
        std::vector<xmlNode *> pages;
        visit(root, [&](xmlNode *node) {
            if (tag(node) == "page") {
                if (pages.size() == page_limit)
                    throw std::runtime_error(invalid);
                pages.push_back(node);
            }
        });
        select_page(result, pages.size(), page);
        root = pages[result.number - 1];
    }
    for (char c : ext)
        result.label += g_ascii_toupper(c);
    result.label += slides ? " · slide text" : " · text";
    Text{result, word || slides}.read(root);
    return result;
}
} // namespace temper::local::document
