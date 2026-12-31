#pragma once
#include "preview_document.hpp"
#include <libxml/tree.h>
#include <map>
#include <vector>

namespace temper::local::document {
// Keep ZIP order for books without a usable spine and index the contents by name.
class Parts {
    using Files = std::map<std::string, std::string, std::less<>>;
    Files files;
    std::vector<std::string> paths;

  public:
    Parts(std::initializer_list<Files::value_type> entries = {}) {
        for (const auto &[path, text] : entries)
            (*this)[path] = text;
    }
    std::string &operator[](const std::string &path) {
        auto [it, inserted] = files.try_emplace(path);
        if (inserted)
            paths.push_back(path);
        return it->second;
    }
    bool contains(std::string_view path) const { return files.contains(path); }
    const std::string &at(std::string_view path) const;
    const auto &names() const { return paths; }
};
struct Part {
    std::string path, name;
};
using Xml = std::unique_ptr<xmlDoc, decltype(&xmlFreeDoc)>;
// Only read XML and text members for document preview. No filesystem access.
Parts unpack(std::string_view bytes);
Xml xml(const Parts &parts, std::string_view path);
std::string_view tag(const xmlNode *node);
std::string attr(const xmlNode *node, std::string_view local_name);
std::string content(const xmlNode *node);
// Callbacks receive elements only, including the root, in reading order.
template <class F> void visit(xmlNode *node, const F &fn) {
    if (!node || node->type != XML_ELEMENT_NODE)
        return;
    fn(node);
    for (auto *p = node->children; p; p = p->next)
        visit(p, fn);
}
// XLSX, PPTX and EPUB, in document order. 'ext' is normalized to
// xlsx/pptx/epub.
std::vector<Part> ordered(const Parts &parts, std::string_view ext);
// ext is the actual lowercase file suffix.
Page workbook(std::string_view ext, const Parts &parts, unsigned page);
Page publication(std::string_view ext, const Parts &parts, unsigned page);
// The first row contains headings. Shorten long fields, escape line breaks, and
// align columns.
void format_rows(Page &result, std::vector<std::vector<std::string>> &rows);
} // namespace temper::local::document
