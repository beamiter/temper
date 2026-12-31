#include "bounded_json.hpp"
#include "preview_document.hpp"

#include <algorithm>
#include <stdexcept>
#include <vector>

namespace temper::local::document {
namespace {
constexpr size_t mib = 1024 * 1024, text_limit = 180 * 1024;
void require(bool ok) {
    if (!ok)
        throw std::runtime_error("Invalid or oversized document.");
}
} // namespace

std::string decode(std::string_view bytes) {
    require(bytes.size() <= 16 * mib);
    if (bytes.empty())
        return {};
    const char *from = "GB18030";
    if (bytes.starts_with("\xff\xfe") || bytes.starts_with("\xfe\xff")) {
        from = bytes.starts_with("\xff\xfe") ? "UTF-16LE" : "UTF-16BE";
        bytes.remove_prefix(2);
        require(bytes.size() % 2 == 0);
    } else {
        require(bytes.find('\0') == bytes.npos);
        if (g_utf8_validate(bytes.data(), bytes.size(), nullptr)) {
            if (bytes.starts_with("\xef\xbb\xbf"))
                bytes.remove_prefix(3);
            return std::string(bytes);
        }
    }
    gsize read = 0, written = 0;
    std::unique_ptr<char, decltype(&g_free)> result(
        g_convert(bytes.data(), bytes.size(), "UTF-8", from, &read, &written, nullptr), g_free);
    require(result && read == bytes.size() && g_utf8_validate(result.get(), written, nullptr));
    return std::string(result.get(), written);
}

namespace {
using View = std::string_view;

Page range(std::string label, unsigned page, unsigned count, unsigned size) {
    require(count <= size * 10000);
    Page result;
    result.pages = std::max(1u, (count + size - 1) / size);
    result.number = page && page <= result.pages ? page : 1;
    if (result.pages > 1) {
        unsigned last = result.number * size;
        label += " · " + std::to_string(last - size + 1) + "–" + std::to_string(std::min(last, count)) +
                 " / " + std::to_string(count);
    }
    result.label = std::move(label);
    return result;
}

// Even if every byte belongs to a CRLF pair, this prefix detects truncation.
// Join before normalizing: notebook source fragments may split a CRLF.
struct Output {
    std::string raw;
    void add(View data) { raw.append(data.substr(0, 2 * (text_limit + 1) - raw.size())); }
    void newline(unsigned depth) {
        if (raw.size() <= text_limit) {
            raw += '\n';
            raw.append(2 * depth, ' ');
        }
    }
    void finish(Page &page, bool physical = false) {
        auto &s = page.text;
        for (size_t i = 0; i < raw.size() && s.size() <= text_limit; ++i) {
            if (raw[i] == '\r' && raw[i + 1] == '\n')
                ++i;
            s += physical && raw[i] == '\r' ? '\n' : raw[i];
        }
        if (s.size() > text_limit) {
            size_t end = text_limit;
            while ((s[end] & 0xc0) == 0x80)
                --end;
            s.resize(end);
            page.truncated = true;
        }
    }
};

// Format directly from the input. Large arrays need no DOM, and validation
// continues beyond the visible prefix without expanding indentation there.
struct InvalidJson {};
struct Formatter {
    View rest;
    Output &out;
    static void check(bool ok) {
        if (!ok)
            throw InvalidJson{};
    }
    bool take(char c) {
        if (!rest.starts_with(c))
            return false;
        rest.remove_prefix(1);
        return true;
    }
    void space() {
        while (!rest.empty() && View(" \n\r\t").find(rest.front()) != View::npos)
            rest.remove_prefix(1);
    }
    unsigned hex() {
        check(rest.size() >= 4);
        unsigned code = 0;
        for (char c : rest.substr(0, 4)) {
            int d = g_ascii_xdigit_value(c);
            check(d >= 0);
            code = 16 * code + d;
        }
        rest.remove_prefix(4);
        return code;
    }
    void quoted() {
        check(take('"'));
        out.add("\"");
        for (;;) {
            View start = rest;
            while (!rest.empty() && rest.front() != '"' && rest.front() != '\\') {
                check(static_cast<unsigned char>(rest.front()) >= 32);
                rest.remove_prefix(1);
            }
            out.add(start.substr(0, start.size() - rest.size()));
            if (take('"')) {
                out.add("\"");
                return;
            }
            View escape = rest;
            check(take('\\') && !rest.empty());
            if (!take('u')) {
                check(View("\"\\/bfnrt").find(rest.front()) != View::npos);
                rest.remove_prefix(1);
                out.add(escape.substr(0, 2));
                continue;
            }
            unsigned c = hex();
            if (c >= 0xd800 && c <= 0xdbff) {
                check(take('\\') && take('u'));
                unsigned low = hex();
                check(low >= 0xdc00 && low <= 0xdfff);
                c = 0x10000 + (c - 0xd800) * 1024 + low - 0xdc00;
            }
            check(g_unichar_validate(c));
            if (c < 32 || c == '"' || c == '\\') {
                out.add(escape.substr(0, 6));
            } else {
                char bytes[6];
                int n = g_unichar_to_utf8(c, bytes);
                out.add({bytes, static_cast<size_t>(n)});
            }
        }
    }
    void digits() {
        check(!rest.empty() && g_ascii_isdigit(rest.front()));
        while (!rest.empty() && g_ascii_isdigit(rest.front()))
            rest.remove_prefix(1);
    }
    void value(unsigned depth) {
        check(depth <= 256);
        space();
        if (rest.starts_with('"'))
            return quoted();
        bool object = take('{');
        if (object || take('[')) {
            char close = object ? '}' : ']';
            out.add(object ? "{" : "[");
            space();
            if (!take(close)) {
                for (;;) {
                    out.newline(depth + 1);
                    if (object) {
                        space();
                        quoted();
                        space();
                        check(take(':'));
                        out.add(": ");
                    }
                    value(depth + 1);
                    space();
                    if (take(close))
                        break;
                    check(take(','));
                    out.add(",");
                }
                out.newline(depth);
            }
            out.add(object ? "}" : "]");
            return;
        }
        for (View literal : {"true", "false", "null"}) {
            if (rest.starts_with(literal)) {
                out.add(literal);
                rest.remove_prefix(literal.size());
                return;
            }
        }
        View start = rest;
        take('-');
        if (!take('0'))
            digits();
        if (take('.'))
            digits();
        if (take('e') || take('E')) {
            if (!take('+'))
                take('-');
            digits();
        }
        out.add(start.substr(0, start.size() - rest.size()));
    }
    void format(unsigned depth) {
        value(depth);
        space();
        check(rest.empty());
    }
};

Page notebook(View raw, unsigned page) {
    auto parser = parse_bounded_object(raw);
    auto *root = json_node_get_object(json_parser_get_root(parser.get()));
    auto *node = json_object_get_member(root, "cells");
    require(node && JSON_NODE_HOLDS_ARRAY(node));
    auto *cells = json_node_get_array(node);
    unsigned count = json_array_get_length(cells);
    auto result = range("Notebook · source cells", page, count, 20);
    unsigned first = (result.number - 1) * 20;
    Output out;
    auto string = [](JsonNode *s) {
        require(s && json_node_get_value_type(s) == G_TYPE_STRING);
        return json_node_get_string(s);
    };
    // Validate every source even on unselected pages. Never use a raw
    // fallback for notebooks: outputs and attachments stay private.
    for (unsigned i = 0; i < count; ++i) {
        auto *cell = json_array_get_element(cells, i);
        require(JSON_NODE_HOLDS_OBJECT(cell));
        auto *object = json_node_get_object(cell);
        auto *kind = string(json_object_get_member(object, "cell_type"));
        auto *source = json_object_get_member(object, "source");
        require(source);
        bool selected = i >= first && i < first + 20;
        if (selected) {
            out.add(i == first ? "[" : "\n\n[");
            out.add(kind);
            out.add("]\n");
        }
        auto fragment = [&](JsonNode *part) {
            auto *text = string(part);
            if (selected)
                out.add(text);
        };
        if (JSON_NODE_HOLDS_ARRAY(source)) {
            auto *pieces = json_node_get_array(source);
            for (unsigned j = 0; j < json_array_get_length(pieces); ++j)
                fragment(json_array_get_element(pieces, j));
        } else {
            fragment(source);
        }
    }
    out.finish(result);
    return result;
}

bool blank(View row) {
    for (auto *p = row.data(); p < row.data() + row.size(); p = g_utf8_next_char(p)) {
        gunichar c = g_utf8_get_char(p);
        if (!g_unichar_isspace(c) && c != 0x85 && !(c >= 0x1c && c <= 0x1f))
            return false;
    }
    return true;
}
} // namespace

Page records(View ext, View bytes, unsigned page) {
    const bool lines = ext == "log" || ext == "srt" || ext == "vtt" || ext == "lrc";
    const bool jsonl = ext == "jsonl" || ext == "ndjson";
    require(lines || jsonl || ext == "ipynb" || ext == "json" || ext == "geojson");
    if (!lines && !jsonl)
        require(bytes.size() <= 4 * mib);
    auto text = decode(bytes);
    if (ext == "ipynb")
        return notebook(text, page);

    std::string label(ext);
    for (auto &c : label)
        c = g_ascii_toupper(c);
    unsigned stride = lines ? 300 : 100, count = 0;
    std::vector<View> kept;
    if (lines || jsonl) {
        // Keep the first page until we know the requested one exists.
        unsigned first = page && page <= 10000 ? (page - 1) * stride : 0;
        View rest(text);
        while (!rest.empty()) {
            size_t end = lines ? rest.find_first_of("\r\n") : rest.find('\n');
            if (end == View::npos)
                end = rest.size();
            else
                end += lines && rest.substr(end).starts_with("\r\n") ? 2 : 1;
            View row = rest.substr(0, end);
            rest.remove_prefix(end);
            if (jsonl && blank(row))
                continue;
            if (count == first)
                kept.clear();
            if (kept.size() < stride)
                kept.push_back(row);
            require(++count <= stride * 10000);
        }
    }
    auto result = range(std::move(label), page, count, stride);
    Output out;
    if (lines) {
        for (auto row : kept)
            out.add(row);
    } else {
        try {
            if (jsonl) {
                out.add("[");
                for (size_t i = 0; i < kept.size(); ++i) {
                    if (i)
                        out.add(",");
                    out.newline(1);
                    Formatter{kept[i], out}.format(1);
                }
                if (!kept.empty())
                    out.newline(0);
                out.add("]");
            } else {
                Formatter{text, out}.format(0);
            }
        } catch (InvalidJson &) {
            out.raw.clear();
            if (jsonl) {
                result.label += " · unformatted";
                for (auto row : kept)
                    out.add(row);
            } else {
                result.label = "Source · unformatted";
                out.add(text);
            }
        }
    }
    out.finish(result, lines);
    return result;
}
} // namespace temper::local::document
