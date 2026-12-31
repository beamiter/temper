#include "document_office.hpp"
#include <algorithm>
#include <set>
#include <stdexcept>

namespace temper::local::document {
namespace {
using namespace std;
constexpr size_t max_parts = 10000;
constexpr size_t max_path = 4096;

[[noreturn]] void invalid() {
    throw runtime_error("Invalid document order.");
}

// Resolve URI path components only against archive member names. Both
// relative and package-root OOXML targets are common in exported files.
string relative(string_view book, string_view link) {
    link = link.substr(0, link.find_first_of("?#"));
    if (link.empty() || link.size() > max_path || link.starts_with("//"))
        return {};
    g_autofree char *raw = g_uri_unescape_segment(link.data(), link.data() + link.size(), nullptr);
    if (!raw)
        return {};
    string_view rest = raw;
    if (rest.starts_with("//") || rest.find_first_of(":\\") != string_view::npos)
        return {};
    string path;
    if (rest.starts_with('/'))
        rest.remove_prefix(1);
    else
        path = book.substr(0, book.rfind('/') + 1);
    while (!rest.empty()) {
        auto slash = rest.find('/');
        auto component = rest.substr(0, slash);
        if (component == "..") {
            if (path.empty())
                return {};
            path.pop_back();
            path.resize(path.rfind('/') + 1);
        } else if (!component.empty() && component != ".") {
            path += component;
            if (slash != string_view::npos)
                path += '/';
        }
        if (slash == string_view::npos)
            break;
        rest.remove_prefix(slash + 1);
    }
    return path.size() <= max_path ? path : string{};
}

// A slide has both an integer id and a namespaced r:id. Only the latter
// resolves through the relationships document.
string relationship(xmlNode *node) {
    for (auto *p = node->properties; p; p = p->next) {
        if (!p->ns || !xmlStrEqual(p->name, BAD_CAST "id"))
            continue;
        auto *raw = xmlNodeListGetString(node->doc, p->children, 1);
        string result = raw ? reinterpret_cast<const char *>(raw) : "";
        xmlFree(raw);
        return result;
    }
    return {};
}

string_view digits(string_view path, string_view stem) {
    if (!path.starts_with(stem) || !path.ends_with(".xml") || path.size() <= stem.size() + 4)
        return {};
    path = path.substr(stem.size(), path.size() - stem.size() - 4);
    if (path.find_first_not_of("0123456789") != string_view::npos)
        return {};
    while (path.size() > 1 && path.front() == '0')
        path.remove_prefix(1);
    return path;
}

} // namespace

vector<Part> ordered(const Parts &parts, string_view ext) {
    bool epub = ext == "epub", sheets = ext == "xlsx";
    if (!epub && !sheets && ext != "pptx")
        invalid();
    string_view stem = sheets ? "xl/worksheets/sheet" : "ppt/slides/slide";
    set<string_view> members;
    for (const auto &path : parts.names()) {
        auto dot = path.rfind('.');
        if (path.size() > max_path)
            invalid();
        if (epub ? (dot != string::npos && (!g_ascii_strcasecmp(path.c_str() + dot, ".xhtml") ||
                                            !g_ascii_strcasecmp(path.c_str() + dot, ".html") ||
                                            !g_ascii_strcasecmp(path.c_str() + dot, ".htm")))
                 : !digits(path, stem).empty())
            members.insert(path);
    }
    if (members.empty() || members.size() > max_parts)
        invalid();

    map<string, string, less<>> links;
    vector<Part> result;
    set<string_view> seen;
    size_t total = 0;
    auto add = [&](string id, string name) {
        auto it = links.find(id);
        if (it == links.end())
            return;
        if (sheets && !seen.insert(it->second).second)
            invalid();
        total += it->second.size() + name.size();
        if (result.size() >= max_parts || total > 8 * 1024 * 1024)
            invalid();
        result.push_back({it->second, std::move(name)});
    };

    string book = sheets ? "xl/workbook.xml" : "ppt/presentation.xml";
    string rels = sheets ? "xl/_rels/workbook.xml.rels" : "ppt/_rels/presentation.xml.rels";
    if (epub && parts.contains("META-INF/container.xml")) {
        auto container = xml(parts, "META-INF/container.xml");
        book.clear();
        visit(xmlDocGetRootElement(container.get()), [&](xmlNode *node) {
            if (tag(node) == "rootfile" && book.empty())
                book = attr(node, "full-path");
        });
        if (book.empty() || book.size() > max_path)
            invalid();
        rels = book;
    } else if (epub)
        book.clear();

    if (!book.empty() && (epub || (parts.contains(book) && parts.contains(rels)))) {
        auto manifest = xml(parts, rels);
        visit(xmlDocGetRootElement(manifest.get()), [&](xmlNode *node) {
            if (tag(node) != (epub ? "item" : "Relationship") || attr(node, "TargetMode") == "External")
                return;
            auto id = attr(node, epub ? "id" : "Id");
            auto path = relative(book, attr(node, epub ? "href" : "Target"));
            if (id.empty() || !members.contains(path))
                return;
            total += path.size();
            if (total > 8 * 1024 * 1024 || !links.emplace(std::move(id), std::move(path)).second)
                invalid();
        });
        auto index = epub ? std::move(manifest) : xml(parts, book);
        visit(xmlDocGetRootElement(index.get()), [&](xmlNode *node) {
            if (tag(node) == (epub ? "itemref" : sheets ? "sheet" : "sldId"))
                add(epub ? attr(node, "idref") : relationship(node), sheets ? attr(node, "name") : "");
        });
    }
    if (result.empty()) {
        for (const auto &path : parts.names())
            if (members.contains(path))
                result.push_back({path, {}});
        if (!epub)
            stable_sort(result.begin(), result.end(), [&](const Part &a, const Part &b) {
                auto x = digits(a.path, stem), y = digits(b.path, stem);
                return x.size() == y.size() ? x < y : x.size() < y.size();
            });
    }
    return result;
}
} // namespace temper::local::document
