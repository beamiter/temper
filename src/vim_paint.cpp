#include "vim_view.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <json-glib/json-glib.h>
#include <memory>

namespace temper::vim {
namespace {
using namespace std;

struct Invalid {};
void require(bool ok) {
    if (!ok)
        throw Invalid{};
}

JsonNode *get(JsonArray *array, guint i) {
    require(i < json_array_get_length(array));
    return json_array_get_element(array, i);
}

JsonArray *list(JsonNode *node, guint limit) {
    require(node && JSON_NODE_HOLDS_ARRAY(node));
    auto *values = json_node_get_array(node);
    require(json_array_get_length(values) <= limit);
    return values;
}

int number(JsonArray *array, guint i, int lo, int hi) {
    auto *node = get(array, i);
    require(json_node_get_value_type(node) == G_TYPE_INT64);
    auto n = json_node_get_int(node);
    require(n >= lo && n <= hi);
    return int(n);
}

string text(JsonArray *array, guint i, size_t limit) {
    auto *node = get(array, i);
    require(json_node_get_value_type(node) == G_TYPE_STRING);
    string value(json_node_get_string(node));
    require(value.size() <= limit);
    for (auto *p = value.c_str(); *p; p = g_utf8_next_char(p)) {
        auto c = g_utf8_get_char(p);
        require(!g_unichar_iscntrl(c) && c != 0x2028 && c != 0x2029);
    }
    return value;
}

template <class Fn> void each(JsonNode *node, guint limit, guint width, Fn fn) {
    auto *items = list(node, limit);
    for (guint i = 0; i < json_array_get_length(items); ++i)
        fn(list(get(items, i), width));
}

void parse_styles(Frame &frame, JsonNode *node) {
    require(JSON_NODE_HOLDS_OBJECT(node));
    auto *styles = json_node_get_object(node);
    require(json_object_get_size(styles) <= 1024);
    JsonObjectIter it;
    const char *name;
    JsonNode *item;
    json_object_iter_init(&it, styles);
    while (json_object_iter_next(&it, &name, &item)) {
        int id;
        auto *end = name + strlen(name);
        auto result = from_chars(name, end, id);
        require(result.ec == errc{} && result.ptr == end && id >= 0);
        auto *style = list(item, 3);
        frame.styles.emplace(id, Style{text(style, 0, 80), text(style, 1, 80), number(style, 2, 0, 63)});
    }
    require(frame.styles.contains(0));
}

void parse_rows(Frame &frame, JsonNode *node) {
    // Vertical and nested splits share screen rows. A span may never cover
    // another window, even if the frame arrives out of drawing order.
    vector<bool> occupied(frame.lines * frame.columns);
    each(node, 1024, 5, [&](JsonArray *row) {
        int y = number(row, 0, 1, frame.lines) - 1;
        int x = number(row, 1, 1, frame.columns) - 1;
        int width = number(row, 2, 1, frame.columns - x);
        for (int i = y * frame.columns + x; i < y * frame.columns + x + width; ++i) {
            require(!occupied[i]);
            occupied[i] = true;
        }
        auto &target = frame.rows.emplace_back(Row{y, x, width, {}});
        if (json_array_get_length(row) == 5) {
            auto *span = list(get(row, 4), 3);
            target.selection_x = number(span, 0, 0, width - 1);
            target.selection_width = number(span, 1, 1, width - target.selection_x);
            target.selection_style = number(span, 2, 0, G_MAXINT);
            require(frame.styles.contains(target.selection_style));
        }
        int right = 0;
        each(get(row, 3), width, 4, [&](JsonArray *run) {
            int offset = number(run, 0, right, width - 1);
            int cells = number(run, 1, 1, width - offset);
            int style = number(run, 2, 0, G_MAXINT);
            require(frame.styles.contains(style));
            target.runs.push_back({offset, cells, style, text(run, 3, 4096)});
            right = offset + cells;
        });
    });
    require(!frame.rows.empty());
}

GdkRGBA color(const string &s, GdkRGBA fallback) {
    GdkRGBA result{};
    if (s.empty() || !gdk_rgba_parse(&result, s.c_str()))
        return fallback;
    result.alpha = 1;
    return result;
}

void fill(cairo_t *cr, GdkRGBA ink, double x, double y, double w, double h) {
    gdk_cairo_set_source_rgba(cr, &ink);
    cairo_rectangle(cr, x, y, w, h);
    cairo_fill(cr);
}

void paint_run(cairo_t *cr, PangoLayout *layout, const Run &run, const Style &style, double width,
               double height, GdkRGBA fg, GdkRGBA bg) {
    fg = color(style.fg, fg);
    bg = color(style.bg, bg);
    if (style.flags & 32)
        swap(fg, bg);
    fill(cr, bg, 0, 0, width, height);
    auto *attrs = pango_attr_list_new();
    if (style.flags & 1)
        pango_attr_list_insert(attrs, pango_attr_weight_new(PANGO_WEIGHT_BOLD));
    if (style.flags & 2)
        pango_attr_list_insert(attrs, pango_attr_style_new(PANGO_STYLE_ITALIC));
    if (style.flags & 12)
        pango_attr_list_insert(attrs, pango_attr_underline_new((style.flags & 8) ? PANGO_UNDERLINE_ERROR
                                                                                 : PANGO_UNDERLINE_SINGLE));
    if (style.flags & 16)
        pango_attr_list_insert(attrs, pango_attr_strikethrough_new(true));
    pango_layout_set_attributes(layout, attrs);
    pango_attr_list_unref(attrs);
    pango_layout_set_text(layout, run.text.c_str(), int(run.text.size()));
    int actual, linesize;
    pango_layout_get_pixel_size(layout, &actual, &linesize);
    if (actual <= 0)
        return;
    cairo_rectangle(cr, 0, 0, width, height);
    cairo_clip(cr);
    // Keep runs on Vim's cell grid when Pango substitutes a CJK font.
    cairo_scale(cr, width / actual, 1.);
    cairo_move_to(cr, 0, floor((height - linesize) / 2));
    gdk_cairo_set_source_rgba(cr, &fg);
    pango_cairo_show_layout(cr, layout);
}
} // namespace

bool Frame::receive(std::string_view json) {
    try {
        require(!json.empty() && json.size() <= 512 * 1024 &&
                g_utf8_validate(json.data(), json.size(), nullptr));
        std::unique_ptr<JsonNode, decltype(&json_node_unref)> root(
            json_from_string(std::string(json).c_str(), nullptr), json_node_unref);
        auto *packet = list(root.get(), 7);
        int kind = number(packet, 0, 0, 2);
        if (!kind) {
            *this = {};
            return true;
        }
        auto *cursor = list(get(packet, 1), 6);
        if (kind == 1) {
            *this = {};
            columns = number(packet, 2, 1, 600);
            lines = number(packet, 3, 1, 1000);
            parse_styles(*this, get(packet, 4));
            parse_rows(*this, get(packet, 5));
            if (json_array_get_length(packet) == 7) {
                int remaining = 2048;
                each(get(packet, 6), 128, 5, [&](JsonArray *item) {
                    int top = number(item, 0, 1, lines) - 1;
                    int left = number(item, 1, 1, columns) - 1;
                    int width = number(item, 2, 1, min(columns - left, remaining));
                    int style = number(item, 3, 0, G_MAXINT);
                    require(styles.contains(style));
                    remaining -= width;
                    overlays.push_back({top, {left, width, style, text(item, 4, 4096)}});
                });
            }
        }
        require(!rows.empty());
        y = number(cursor, 0, 1, lines) - 1;
        x = number(cursor, 1, 1, columns) - 1;
        mode = text(cursor, 2, 1);
        require(mode == "n" || mode == "i" || mode == "R" || mode == "v" || mode == "V" || mode == "b");
        cursor_cells = json_array_get_length(cursor) == 6 ? number(cursor, 5, 1, min(2, columns - x)) : 1;
        line = number(cursor, 3, 1, G_MAXINT);
        column = number(cursor, 4, 1, G_MAXINT);
        return true;
    } catch (const Invalid &) {
        *this = {};
        return false;
    }
}

bool Frame::fits(VteTerminal *vte) const {
    if (rows.empty() || columns != vte_terminal_get_column_count(vte) ||
        lines != vte_terminal_get_row_count(vte) || vte_terminal_get_has_selection(vte))
        return false;
    auto *adj = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(vte));
    if (adj && gtk_adjustment_get_value(adj) + gtk_adjustment_get_page_size(adj) + .5 <
                   gtk_adjustment_get_upper(adj))
        return false;
    return std::ranges::any_of(
        rows, [this](const Row &r) { return y == r.y && x >= r.x && x + cursor_cells <= r.x + r.width; });
}

void Frame::draw(GtkWidget *area, cairo_t *cr, VteTerminal *vte) const {
    graphene_point_t origin{}, position{};
    if (!fits(vte) || !gtk_widget_compute_point(GTK_WIDGET(vte), area, &origin, &position))
        return;
    cairo_translate(cr, position.x, position.y);
    int w = vte_terminal_get_char_width(vte), h = vte_terminal_get_char_height(vte);
    if (w < 1 || h < 1)
        return;
    auto *layout = gtk_widget_create_pango_layout(area, nullptr);
    auto *font = pango_font_description_copy(vte_terminal_get_font(vte));
    double size = pango_font_description_get_size(font) * vte_terminal_get_font_scale(vte);
    if (pango_font_description_get_size_is_absolute(font))
        pango_font_description_set_absolute_size(font, size);
    else
        pango_font_description_set_size(font, int(size));
    pango_layout_set_font_description(layout, font);
    pango_font_description_free(font);
    pango_layout_set_auto_dir(layout, false);
    auto &normal = styles.at(0);
    GdkRGBA base{};
    vte_terminal_get_color_background_for_draw(vte, &base);
    base.alpha = 1;
    auto bg = color(normal.bg, base);
    auto fg = color(normal.fg, bg.green > .55f ? GdkRGBA{.1f, .12f, .15f, 1} : GdkRGBA{.87f, .9f, .96f, 1});
    for (const auto &row : rows) {
        fill(cr, bg, row.x * w, row.y * h, row.width * w, h);
        auto draw_run = [&](const Run &run, const Style &style) {
            cairo_save(cr);
            cairo_translate(cr, (row.x + run.x) * w, row.y * h);
            paint_run(cr, layout, run, style, run.width * w, h, fg, bg);
            cairo_restore(cr);
        };
        for (const auto &run : row.runs)
            draw_run(run, styles.at(run.style));
        if (!row.selection_width)
            continue;
        // Clip the same shaped text rather than splitting a ligature or CJK
        // cluster at the selection edge. The span may also include tab cells.
        const auto &visual = styles.at(row.selection_style);
        const int left = (row.x + row.selection_x) * w;
        const int top = row.y * h;
        cairo_save(cr);
        cairo_rectangle(cr, left, top, row.selection_width * w, h);
        cairo_clip(cr);
        auto tint = [&](Style style) {
            if (!visual.fg.empty())
                style.fg = visual.fg;
            if (!visual.bg.empty())
                style.bg = visual.bg;
            style.flags = (style.flags & ~32) | visual.flags;
            return style;
        };
        auto background = tint(normal);
        fill(cr, (background.flags & 32) ? color(background.fg, fg) : color(background.bg, bg), left, top,
             row.selection_width * w, h);
        for (const auto &run : row.runs)
            if (run.x + run.width > row.selection_x && run.x < row.selection_x + row.selection_width)
                draw_run(run, tint(styles.at(run.style)));
        cairo_restore(cr);
    }
    int cursor_width = cursor_cells * w;
    if (!gtk_widget_has_focus(GTK_WIDGET(vte))) {
        gdk_cairo_set_source_rgba(cr, &fg);
        cairo_set_line_width(cr, 1);
        cairo_rectangle(cr, x * w + .5, y * h + .5, cursor_width - 1, h - 1);
        cairo_stroke(cr);
    } else if (mode == "i") {
        fill(cr, fg, x * w, y * h, 2, h);
    } else if (mode == "R") {
        fill(cr, fg, x * w, y * h + h - 2, cursor_width, 2);
    } else {
        cairo_set_operator(cr, CAIRO_OPERATOR_DIFFERENCE);
        fill(cr, {1, 1, 1, 1}, x * w, y * h, cursor_width, h);
    }
    // The cursor is below Vim's popups and completion menu.
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    for (const auto &[top, run] : overlays) {
        cairo_save(cr);
        cairo_translate(cr, run.x * w, top * h);
        paint_run(cr, layout, run, styles.at(run.style), run.width * w, h, fg, bg);
        cairo_restore(cr);
    }
    g_object_unref(layout);
}
} // namespace temper::vim
