#include "phone_screen.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <deque>
#include <string>
#include <string_view>
#include <vector>

namespace temper {
namespace {
using namespace std;
// jterm_core/adapters/terminal_remote/wire.rs v1.
constexpr size_t max_rows = 160, max_cols = 512, max_text = 128 * 1024, max_runs = 4096;
constexpr unsigned bold = 1, underline = 8, cursor = 16, italic = 32;

struct Paint {
    int fg = -1, bg = -1;
    unsigned flags = 0;
    bool operator==(const Paint &) const = default;
};
struct Span {
    size_t end;
    Paint paint;
};
struct Run {
    string text;
    Paint paint;
};
using Row = vector<Run>;

bool unsafe(gunichar c) {
    return g_unichar_iscntrl(c) || c == 0x061c || c == 0x200e || c == 0x200f ||
           (c >= 0x2028 && c <= 0x202e) || (c >= 0x2066 && c <= 0x2069);
}

int rgb(string_view value) {
    if (value.size() != 7 || value.front() != '#')
        return -1;
    int number = 0;
    auto end = value.data() + value.size();
    auto result = from_chars(value.data() + 1, end, number, 16);
    return result.ec == errc{} && result.ptr == end && number >= 0 ? 0x1000000 | number : -1;
}

// VTE exposes style via its copy-as-HTML API. Use that only for decoration
// offsets, validated byte-for-byte against the visible plain text. No markup,
// href, OSC metadata, or other attributes are included in a frame.
struct Styles {
    string_view visible;
    vector<Paint> stack{{}};
    vector<Span> spans;
    size_t offset = 0;
    bool valid = true;

    static void enter(GMarkupParseContext *, const char *tag, const char **names, const char **values,
                      gpointer p, GError **) {
        auto &s = *static_cast<Styles *>(p);
        auto paint = s.stack.back();
        string_view element = tag;
        if (element == "b")
            paint.flags |= bold;
        if (element == "i")
            paint.flags |= italic;
        if (element == "u")
            paint.flags |= underline;
        for (int i = 0; names[i]; ++i) {
            string_view name = names[i], value = values[i];
            if (element == "font" && name == "color")
                paint.fg = rgb(value);
            if (element == "span" && name == "style" && value.starts_with("background-color:"))
                paint.bg = rgb(value.substr(17));
        }
        s.stack.push_back(paint);
    }
    static void leave(GMarkupParseContext *, const char *, gpointer p, GError **) {
        auto &s = *static_cast<Styles *>(p);
        if (s.stack.size() > 1)
            s.stack.pop_back();
    }
    static void content(GMarkupParseContext *, const char *data, gsize n, gpointer p, GError **) {
        auto &s = *static_cast<Styles *>(p);
        if (!n || !s.valid)
            return;
        if (s.visible.substr(s.offset, n) != string_view(data, n) || s.spans.size() >= max_rows * max_cols) {
            s.valid = false;
            return;
        }
        s.offset += n;
        if (!s.spans.empty() && s.spans.back().paint == s.stack.back())
            s.spans.back().end = s.offset;
        else
            s.spans.push_back({s.offset, s.stack.back()});
    }
    bool read(VteTerminal *vte) {
        g_autofree char *html = vte_terminal_get_text_format(vte, VTE_FORMAT_HTML);
        if (!html)
            return false;
        constexpr GMarkupParser callbacks{enter, leave, content, nullptr, nullptr};
        g_autoptr(GMarkupParseContext) ctx =
            g_markup_parse_context_new(&callbacks, GMarkupParseFlags(0), this, nullptr);
        bool ok = g_markup_parse_context_parse(ctx, html, -1, nullptr) &&
                  g_markup_parse_context_end_parse(ctx, nullptr) && valid && offset == visible.size();
        if (!ok)
            spans.clear();
        return ok;
    }
};

void append(Row &row, Paint paint, string_view text) {
    if (row.empty() || row.back().paint != paint)
        row.push_back({{}, paint});
    row.back().text.append(text);
}

struct Screen {
    int width, height;
    int cursor_row = -1, cursor_col = -1;
    bool clipped = false;
    deque<Row> rows;
    int x = 0, y = 0;
    size_t row_bytes = 0;

    void line() {
        if (rows.size() == max_rows)
            rows.pop_front();
        rows.emplace_back();
        row_bytes = 0;
        x = 0;
        ++y;
    }
    void glyph(string_view value, int cells, Paint paint) {
        if (cells && x + cells > width)
            line();
        if (x + cells <= min(width, int(max_cols)) && value.size() + row_bytes <= max_text) {
            if (y - 1 == cursor_row && cursor_col >= x && cursor_col < x + cells)
                paint.flags |= cursor;
            if (!cells && !rows.back().empty())
                paint = rows.back().back().paint;
            append(rows.back(), paint, value);
            row_bytes += value.size();
        } else
            clipped = true;
        x += cells;
    }
    void finish_line() {
        if (y - 1 == cursor_row && cursor_col >= x && cursor_col < min(width, int(max_cols))) {
            while (x < cursor_col)
                glyph(" ", 1, {});
            glyph(" ", 1, {});
        }
    }

    void capture(VteTerminal *vte) {
        // Bound work even for extreme geometries. VTE's visible snapshot is
        // the only reliable row source across alternate-buffer transitions.
        if (width < 1 || height < 1 || width > 4096 || height > 2048 || width * height > 512 * 1024) {
            clipped = true;
            line();
            return;
        }
        clipped = width > int(max_cols) || height > int(max_rows);
        g_autofree char *raw = vte_terminal_get_text_format(vte, VTE_FORMAT_TEXT);
        // A cell may have arbitrarily many combining marks. Reject extreme
        // exports before generating a second, larger copy with decorations.
        constexpr size_t max_capture = 2 * 1024 * 1024;
        auto bytes = raw ? strnlen(raw, max_capture + 1) : 0;
        if (!raw || bytes > max_capture || !g_utf8_validate(raw, bytes, nullptr)) {
            clipped = true;
            line();
            return;
        }
        string_view value(raw, bytes);
        Styles styles{value, {{}}, {}};
        if (size_t(width) * height > 2 * max_rows * max_cols || !styles.read(vte))
            clipped = true;
        const bool wide = vte_terminal_get_cjk_ambiguous_width(vte) == 2;
        // VTE reports absolute cursor rows, while the adjustment is relative
        // to retained lines. Omit the cursor when it cannot be correlated.
        auto *adj = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(vte));
        long cx = 0, cy = 0;
        vte_terminal_get_cursor_position(vte, &cx, &cy);
        if (adj) {
            auto first = long(floor(gtk_adjustment_get_value(adj)));
            if (cx >= 0 && cx < width && cy >= first && cy < first + height) {
                cursor_row = int(cy - first);
                cursor_col = int(cx);
            }
        }
        line();
        size_t span = 0;
        for (auto *ptr = raw; *ptr;) {
            auto *next = g_utf8_next_char(ptr);
            auto c = g_utf8_get_char(ptr);
            size_t offset = ptr - raw;
            while (span < styles.spans.size() && offset >= styles.spans[span].end)
                ++span;
            auto paint = span < styles.spans.size() ? styles.spans[span].paint : Paint{};
            if (c == '\n') {
                finish_line();
                if (*next)
                    line();
            } else if (c == '\t') {
                int spaces = min(8 - x % 8, max(1, width - x));
                for (int i = 0; i < spaces; ++i)
                    glyph(" ", 1, paint);
            } else if (unsafe(c)) {
                glyph(" ", 1, paint);
            } else {
                int cells = g_unichar_iszerowidth(c)                                 ? 0
                            : (wide ? g_unichar_iswide_cjk(c) : g_unichar_iswide(c)) ? 2
                                                                                     : 1;
                glyph(string_view(ptr, next - ptr), cells, paint);
            }
            ptr = next;
        }
        finish_line();
        if (y > height) {
            clipped = true;
            while (rows.size() > size_t(height))
                rows.pop_front();
        }
        while (y < height)
            line();
    }

    JsonArray *encode() {
        // Newest rows take priority. Decorations are discarded before text.
        size_t remaining = max_text, budget = max_runs;
        for (auto it = rows.rbegin(); it != rows.rend(); ++it) {
            auto &row = *it;
            if (row.size() > budget) {
                Row plain;
                for (auto &run : row)
                    append(plain, {-1, -1, run.paint.flags & cursor}, run.text);
                row = std::move(plain);
                clipped = true;
            }
            budget -= min(budget, row.size());
            for (auto &run : row) {
                if (run.text.size() > remaining) {
                    while (remaining && (static_cast<unsigned char>(run.text[remaining]) & 0xc0) == 0x80)
                        --remaining;
                    run.text.resize(remaining);
                    clipped = true;
                }
                remaining -= run.text.size();
            }
        }
        auto *output = json_array_new();
        for (auto &row : rows) {
            auto *line = json_array_new();
            for (auto &run : row) {
                if (run.text.empty())
                    continue;
                auto *tuple = json_array_new();
                json_array_add_string_element(tuple, run.text.c_str());
                json_array_add_int_element(tuple, run.paint.fg);
                json_array_add_int_element(tuple, run.paint.bg);
                json_array_add_int_element(tuple, run.paint.flags);
                json_array_add_array_element(line, tuple);
            }
            json_array_add_array_element(output, line);
        }
        return output;
    }
};
} // namespace

JsonObject *phone_frame(VteTerminal *vte, uint32_t generation, bool writable) {
    Screen screen{};
    screen.width = int(vte_terminal_get_column_count(vte));
    screen.height = int(vte_terminal_get_row_count(vte));
    screen.capture(vte);
    auto *frame = json_object_new();
    json_object_set_array_member(frame, "rows", screen.encode());
    json_object_set_int_member(frame, "cols", std::clamp(screen.width, 1, int(max_cols)));
    json_object_set_int_member(frame, "history", 0);
    json_object_set_boolean_member(frame, "alternate",
                                   g_object_get_data(G_OBJECT(vte), "temper-phone-alternate") != nullptr);
    json_object_set_int_member(frame, "generation", generation);
    json_object_set_boolean_member(frame, "writable", writable);
    json_object_set_boolean_member(frame, "clipped", screen.clipped);
    // Opaque cache validator, computed before adding the revision field.
    g_autoptr(JsonNode) node = json_node_new(JSON_NODE_OBJECT);
    json_node_set_object(node, frame);
    g_autofree char *data = json_to_string(node, false);
    g_autofree char *digest = g_compute_checksum_for_string(G_CHECKSUM_SHA256, data, -1);
    digest[16] = 0;
    json_object_set_string_member(frame, "revision", digest);
    return frame;
}
} // namespace temper
