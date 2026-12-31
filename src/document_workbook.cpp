#include "document_office.hpp"
#include <algorithm>
#include <charconv>
#include <stdexcept>

namespace temper::local::document {
namespace {
using namespace std;
using Row = vector<string>;
constexpr unsigned per_page = 200, per_group = 16, max_pages = 10000;

void require(bool ok) {
    if (!ok)
        throw runtime_error("Invalid or oversized spreadsheet.");
}

unsigned number(string_view s) {
    while (!s.empty() && g_ascii_isspace(s.front()))
        s.remove_prefix(1);
    while (!s.empty() && g_ascii_isspace(s.back()))
        s.remove_suffix(1);
    if (s.starts_with('+'))
        s.remove_prefix(1);
    require(!s.empty());
    unsigned n = 0;
    auto [end, error] = from_chars(s.data(), s.data() + s.size(), n);
    require(error == errc{} && end == s.data() + s.size());
    return n;
}

unsigned repeat(xmlNode *node, const char *key) {
    auto raw = attr(node, key);
    if (raw.empty() && !xmlHasProp(node, BAD_CAST key))
        return 1;
    unsigned n = number(raw);
    require(n > 0);
    return n;
}

// Keep one scalar beyond the longest display option. A single shared or
// repeated value may otherwise be copied into thousands of visible cells.
string prefix(string_view text, unsigned limit = 49) {
    size_t bytes = 0;
    for (unsigned i = 0; i < limit && bytes < text.size(); ++i)
        bytes = g_utf8_next_char(text.data() + bytes) - text.data();
    return string(text.substr(0, bytes));
}

// Excel uses only the text of a value element. A nested element (for
// example an extension or formula) is not part of its stored value.
string direct_text(xmlNode *node) {
    string text;
    for (auto *p = node->children; p && p->type != XML_ELEMENT_NODE; p = p->next)
        if ((p->type == XML_TEXT_NODE || p->type == XML_CDATA_SECTION_NODE) && p->content)
            text += reinterpret_cast<const char *>(p->content);
    return text;
}

string rich_text(xmlNode *node) {
    string text;
    visit(node, [&](xmlNode *item) {
        if (tag(item) == "t" && text.size() < 49 * 4)
            text += prefix(direct_text(item));
    });
    return prefix(text);
}

vector<string> strings(const Parts &parts) {
    vector<string> shared;
    if (parts.contains("xl/sharedStrings.xml")) {
        auto doc = xml(parts, "xl/sharedStrings.xml");
        for (auto *p = xmlDocGetRootElement(doc.get())->children; p; p = p->next)
            if (tag(p) == "si")
                shared.push_back(rich_text(p));
    }
    return shared;
}

unsigned column(string_view ref) {
    auto n = ref.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ");
    require(n >= 1 && n <= 3 && ref.find_first_not_of("0123456789", n) == string_view::npos);
    unsigned col = 0;
    for (char c : ref.substr(0, n))
        col = col * 26 + c - 'A' + 1;
    return col - 1;
}

// A formula can establish the column even if it has no cached result.
// Never interpret its expression or look up an external reference.
string saved(xmlNode *cell, const vector<string> &shared, bool &formula) {
    xmlNode *value = nullptr;
    for (auto *p = cell->children; p; p = p->next) {
        if (tag(p) == "v" && !value)
            value = p;
        if (tag(p) == "f")
            formula = true;
    }
    auto type = attr(cell, "t");
    if (type == "inlineStr")
        return rich_text(cell);
    auto text = value ? direct_text(value) : string{};
    if (type == "s" && !text.empty()) {
        unsigned index = number(text);
        require(index < shared.size());
        return shared[index];
    }
    return prefix(text);
}

void words(xmlNode *node, string &out) {
    for (auto *p = node->children; p; p = p->next) {
        if (p->type == XML_ELEMENT_NODE)
            words(p, out);
        else if ((p->type == XML_TEXT_NODE || p->type == XML_CDATA_SECTION_NODE) && p->content) {
            if (!out.empty())
                out += ' ';
            out += reinterpret_cast<const char *>(p->content);
        }
    }
}

string ods_value(xmlNode *node) {
    string text;
    words(node, text);
    for (auto *p = text.c_str(); *p; p = g_utf8_next_char(p))
        if (!g_unichar_isspace(g_utf8_get_char(p)))
            return prefix(text);
    for (auto name : {"value", "date-value", "boolean-value", "time-value", "string-value"})
        if (auto s = attr(node, name); !s.empty())
            return prefix(s);
    return {};
}

struct Shape {
    unsigned rows = 0, columns = 0; // excludes the heading
    unsigned groups() const { return max(1u, (columns + per_group - 1) / per_group); }
    unsigned pages() const { return groups() * max(1u, (rows + per_page - 1) / per_page); }
};

struct Projection {
    unsigned offset, first, last;
    vector<Row> rows;
    unsigned fields() const { return last - first + (first != 0); }

    // Input positions are zero based and include the header. Intersect both
    // axes with the page before filling any values, including a repeated row 0.
    void put(unsigned y, unsigned height, unsigned x, unsigned width, const string &value) {
        auto fill = [&](Row &row) {
            // An ODS gap has no cells at all. A populated row whose values
            // are in another column group still needs its column separators.
            if (row.empty())
                row.resize(fields());
            if (first && !x)
                row[0] = value;
            for (unsigned c = max(first, x); c < min(last, x + width); ++c)
                row[c - first + (first != 0)] = value;
        };
        if (!y)
            fill(rows[0]);
        unsigned end = min(y + height, offset + unsigned(rows.size()));
        for (unsigned r = max(y, offset + 1); r < end; ++r)
            fill(rows[r - offset]);
    }
};

Shape scan(xmlNode *root, bool ods, const vector<string> &shared, Projection *page) {
    Shape shape;
    uint64_t y = 0;
    visit(root, [&](xmlNode *row) {
        if (tag(row) != (ods ? "table-row" : "row"))
            return;
        unsigned height = ods ? repeat(row, "number-rows-repeated") : 1;
        require(height <= 1048576);
        uint64_t x = 0;
        bool used = !ods; // XLSX counts each explicit row, even when empty.
        for (auto *c = row->children; c; c = c->next) {
            if (c->type != XML_ELEMENT_NODE || (!ods && tag(c) != "c"))
                continue;
            unsigned width = ods ? repeat(c, "number-columns-repeated") : 1;
            if (!ods) {
                if (auto ref = attr(c, "r"); !ref.empty())
                    x = column(ref);
                require(x < 16384);
            }
            bool formula = false;
            auto value = ods ? ods_value(c) : saved(c, shared, formula);
            if (!value.empty() || formula) {
                require(x + width <= per_group * max_pages && y + height <= 1 + per_page * max_pages);
                used = true;
                shape.columns = max(shape.columns, unsigned(x + width));
                if (page)
                    page->put(y, height, x, width, value);
            }
            x += width;
        }
        y += height;
        // ODS files can end with a million empty rows. Only count a gap
        // after seeing a populated row past it, on any column group.
        if (used) {
            require(y <= 1 + per_page * max_pages);
            shape.rows = y - 1;
        }
    });
    return shape;
}

string title(const string &name, Page &result) {
    auto text = prefix(name, 128);
    result.truncated |= name.size() > text.size();
    char quote = text.find('\'') != string::npos && text.find('"') == string::npos ? '"' : '\'';
    string out(1, quote);
    for (char c : text) {
        if (c == quote || c == '\\')
            out += '\\';
        if (c == '\n')
            out += "\\n";
        else if (c == '\r')
            out += "\\r";
        else if (c == '\t')
            out += "\\t";
        else
            out += c;
    }
    return out + quote + "\n\n";
}
} // namespace

Page workbook(string_view ext, const Parts &parts, unsigned page) {
    bool ods = ext == "ods";
    require(ods || ext == "xlsx" || ext == "xlsm" || ext == "xltx" || ext == "xltm");
    Xml doc(nullptr, xmlFreeDoc);
    vector<xmlNode *> tables;
    vector<Part> sheets;
    vector<string> shared;
    if (ods) {
        doc = xml(parts, "content.xml");
        visit(xmlDocGetRootElement(doc.get()), [&](xmlNode *node) {
            if (tag(node) != "table")
                return;
            require(tables.size() < max_pages);
            for (auto *parent = node->parent; parent && parent->type == XML_ELEMENT_NODE;
                 parent = parent->parent)
                require(tag(parent) != "table");
            tables.push_back(node);
        });
    } else {
        sheets = ordered(parts, "xlsx");
        size_t total = 0;
        for (auto &sheet : sheets) {
            total += parts.at(sheet.path).size();
            require(total <= 32 * 1024 * 1024);
        }
        shared = strings(parts);
    }

    // Count in workbook order without holding multiple Excel trees. Parse
    // the selected sheet again once its final row and column bounds are known.
    auto read = [&](size_t i, Projection *out) {
        if (ods)
            return scan(tables[i], true, shared, out);
        auto sheet = xml(parts, sheets[i].path);
        return scan(xmlDocGetRootElement(sheet.get()), false, shared, out);
    };
    size_t count = ods ? tables.size() : sheets.size();
    require(count && count <= max_pages);
    vector<Shape> shapes;
    Page result;
    result.pages = 0;
    for (size_t i = 0; i < count; ++i) {
        shapes.push_back(read(i, nullptr));
        result.pages += shapes.back().pages();
        require(result.pages <= max_pages);
    }
    result.number = page && page <= result.pages ? page : 1;
    unsigned remaining = result.number - 1;
    size_t index = 0;
    while (remaining >= shapes[index].pages())
        remaining -= shapes[index++].pages();
    auto shape = shapes[index];
    unsigned offset = remaining / shape.groups() * per_page;
    unsigned first = remaining % shape.groups() * per_group;
    unsigned last = min(shape.columns, first + per_group);
    unsigned end = min(shape.rows, offset + per_page);
    Projection view{offset, first, last, vector<Row>(end - offset + 1)};
    if (!ods)
        for (auto &row : view.rows)
            row.resize(view.fields());
    read(index, &view);
    format_rows(result, view.rows);
    auto name = ods ? attr(tables[index], "name") : sheets[index].name;
    if (!name.empty()) {
        result.text.insert(0, title(name, result));
        if (result.table_rule_line)
            result.table_rule_line += 2;
    }

    for (char c : ext)
        result.label += g_ascii_toupper(c);
    result.label += " · sheet " + to_string(index + 1) + "/" + to_string(count);
    if (shape.rows)
        result.label += " · " + to_string(offset + 1) + "–" + to_string(end) + " / " + to_string(shape.rows);
    if (shape.groups() > 1)
        result.label += " · cols " + to_string(first + 1) + "–" + to_string(last) + " / " +
                        to_string(shape.columns) + (first ? " + col 1" : "");
    return result;
}
} // namespace temper::local::document
