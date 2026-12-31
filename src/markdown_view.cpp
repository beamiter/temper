#include "markdown_view.hpp"
#include "ui.hpp"
#include <algorithm>
#include <gtksourceview/gtksource.h>

namespace temper::local::markdown {
namespace {
using namespace ui;
using std::string;
using std::string_view;

void install_style(GdkDisplay *display) {
    constexpr auto key = "temper-markdown-style";
    if (g_object_get_data(G_OBJECT(display), key))
        return;
    constexpr auto style = R"CSS(
.temper-md { padding: 16px 24px 28px; color: #dbe3ed; background: #131b26; }
.temper-md .md-text { font-size: 1.08em; }
.temper-md .md-heading { color: #f5f8fc; font-weight: 700; }
.temper-md .md-h1 { font-size: 1.85em; padding-bottom: 7px; border-bottom: 1px solid #354256; }
.temper-md .md-h2 { font-size: 1.5em; }
.temper-md .md-h3 { font-size: 1.28em; }
.temper-md .md-h4 { font-size: 1.15em; }
.temper-md .md-h5 { font-size: 1.07em; color: #c0d1e6; }
.temper-md .md-h6 { font-size: 1em; color: #a8bcd4; }
.temper-md .md-marker { color: #ffba83; font-weight: 600; }
.temper-md .md-done { color: #94dabb; }
.temper-md .md-quote { color: #c5d5e8; background: #1a2635; padding: 9px 13px;
                         border-left: 3px solid #eea566; border-radius: 2px 6px 6px 2px; }
.temper-md .md-table { background: #36455a; padding: 1px; }
.temper-md .md-cell { padding: 6px 11px; background: #18222f; }
.temper-md .md-even { background: #1d2938; }
.temper-md .md-th { background: #29394d; color: #f0f5ff; font-weight: bold; }
.temper-md .md-code { background: #1e1e1e; border: 1px solid #374557; border-radius: 8px; }
.temper-md .md-code-bar { background: #223043; color: #b4cdea; border-radius: 7px 7px 0 0;
                           font-size: 0.95em; font-weight: 600; padding: 3px 7px 3px 13px; }
.temper-md .md-code-bar button { padding: 2px 9px; min-height: 22px; min-width: 54px; }
.temper-md .md-literal { font-family: monospace; color: #e5edf7; padding: 9px 13px; }
.temper-md separator { background: #374557; min-height: 1px; }
)CSS";
    auto *provider = gtk_css_provider_new();
    gtk_css_provider_load_from_string(provider, style);
    gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(provider),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 2);
    g_object_unref(provider);
    g_object_set_data(G_OBJECT(display), key, GINT_TO_POINTER(1));
}

// Pango ranges are byte offsets in the final visible string, without the
// inline delimiters. Links and HTML stay literal and cannot become actions.
GtkWidget *prose(string_view text) {
    string plain;
    g_autoptr(PangoAttrList) attrs = pango_attr_list_new();
    pango_attr_list_insert(attrs, pango_attr_line_height_new(1.23));
    for (const auto &run : runs(text)) {
        auto begin = plain.size();
        plain += run.text;
        auto apply = [&](PangoAttribute *a) {
            a->start_index = begin;
            a->end_index = plain.size();
            pango_attr_list_insert(attrs, a);
        };
        switch (run.style) {
        case Style::Bold:
            apply(pango_attr_weight_new(PANGO_WEIGHT_BOLD));
            break;
        case Style::Italic:
            apply(pango_attr_style_new(PANGO_STYLE_ITALIC));
            break;
        case Style::Strike:
            apply(pango_attr_strikethrough_new(true));
            break;
        case Style::Code:
            apply(pango_attr_family_new("monospace"));
            apply(pango_attr_foreground_new(0xabab, 0xdada, 0xffff));
            apply(pango_attr_background_new(0x2424, 0x3434, 0x4949));
            break;
        case Style::Plain:
            break;
        }
    }
    auto *w = gtk_label_new(plain.c_str());
    auto *label = GTK_LABEL(w);
    gtk_label_set_xalign(label, 0);
    gtk_label_set_selectable(label, true);
    gtk_label_set_wrap(label, true);
    gtk_label_set_wrap_mode(label, PANGO_WRAP_WORD_CHAR);
    gtk_label_set_attributes(label, attrs);
    return expand(styled(w, "md-text"));
}

GtkWidget *horizontal(GtkWidget *child) {
    auto *w = gtk_scrolled_window_new();
    auto *s = GTK_SCROLLED_WINDOW(w);
    gtk_scrolled_window_set_policy(s, GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
    gtk_scrolled_window_set_child(s, child);
    return expand(w);
}

GtkWidget *table(const Block &block) {
    auto *grid = styled(gtk_grid_new(), "md-table");
    gtk_widget_set_vexpand(grid, false);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 1);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 1);
    // The parser bounds all tables together to 1024 cells.
    int y = 0;
    for (const auto &row : block.rows) {
        int x = 0;
        for (const auto &cell : row) {
            auto *w = styled(prose(cell), "md-cell");
            if (!y)
                styled(w, "md-th");
            else if (!(y % 2))
                styled(w, "md-even");
            gtk_widget_set_vexpand(w, true);
            gtk_label_set_width_chars(GTK_LABEL(w),
                                      std::clamp<int>(g_utf8_strlen(cell.c_str(), -1) + 2, 5, 14));
            gtk_label_set_max_width_chars(GTK_LABEL(w), 36);
            gtk_grid_attach(GTK_GRID(grid), w, x++, y, 1, 1);
        }
        ++y;
    }
    return horizontal(grid);
}

GtkSourceLanguage *language(string tag) {
    for (char &c : tag)
        c = g_ascii_tolower(c);
    static constexpr std::pair<string_view, string_view> aliases[] = {
        {"py", "python3"},    {"python", "python3"}, {"rs", "rust"},  {"c++", "cpp"},  {"ts", "typescript"},
        {"javascript", "js"}, {"bash", "sh"},        {"shell", "sh"}, {"yml", "yaml"}, {"c#", "csharp"}};
    for (auto [from, to] : aliases)
        if (tag == from)
            tag = to;
    auto *lang =
        gtk_source_language_manager_get_language(gtk_source_language_manager_get_default(), tag.c_str());
    return lang && !gtk_source_language_get_hidden(lang) ? lang : nullptr;
}

GtkWidget *code_text(const Block &block, size_t &budget) {
    const auto &code = block.text;
    // Avoid constructing hundreds of source views for collections of snippets.
    // Very long text still uses a scrollable text view to bound its height.
    auto lines = 1 + std::count(code.begin(), code.end(), '\n');
    bool highlight = budget && !block.info.empty() && code.size() <= 64000;
    auto *lang = highlight ? language(block.info) : nullptr;
    if (!lang && code.size() <= 64000 && lines <= 20) {
        auto *w = gtk_label_new(code.c_str());
        gtk_label_set_selectable(GTK_LABEL(w), true);
        gtk_label_set_xalign(GTK_LABEL(w), 0);
        return horizontal(styled(w, "md-literal"));
    }
    auto *w = lang ? gtk_source_view_new() : gtk_text_view_new();
    auto *view = GTK_TEXT_VIEW(w);
    gtk_text_view_set_editable(view, false);
    gtk_text_view_set_cursor_visible(view, false);
    gtk_text_view_set_monospace(view, true);
    gtk_text_view_set_left_margin(view, 12);
    gtk_text_view_set_right_margin(view, 12);
    auto *buffer = gtk_text_view_get_buffer(view);
    gtk_text_buffer_set_enable_undo(buffer, false);
    if (lang) {
        gtk_source_view_set_tab_width(GTK_SOURCE_VIEW(w), 4);
        gtk_source_buffer_set_highlight_matching_brackets(GTK_SOURCE_BUFFER(buffer), false);
        auto *styles = gtk_source_style_scheme_manager_get_default();
        if (auto *dark = gtk_source_style_scheme_manager_get_scheme(styles, "Adwaita-dark"))
            gtk_source_buffer_set_style_scheme(GTK_SOURCE_BUFFER(buffer), dark);
        gtk_source_buffer_set_language(GTK_SOURCE_BUFFER(buffer), lang);
        --budget;
    }
    gtk_text_buffer_set_text(buffer, code.c_str(), code.size());
    auto *s = gtk_scrolled_window_new();
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(s), w);
    gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(s), 20 * std::min<int>(lines, 20) + 8);
    return expand(pad(s, 5));
}

GtkWidget *code_card(const Block &block, size_t &budget) {
    auto *card = styled(column(0), "md-code");
    auto *bar = add(card, styled(row(), "md-code-bar"));
    add(bar, expand(label(block.info.empty() ? "code" : block.info)));
    auto *copy = add(bar, styled(gtk_button_new_with_label("Copy"), "flat"));
    gtk_widget_set_tooltip_text(copy, "Copy code without fences");
    connect(copy, "clicked", [copy, text = block.text] {
        if (!gtk_widget_get_mapped(copy) || !gtk_widget_is_sensitive(copy))
            return;
        ui::copy(copy, text);
        if (!g_strcmp0(gtk_button_get_label(GTK_BUTTON(copy)), "Copy")) {
            gtk_button_set_label(GTK_BUTTON(copy), "Copied");
            // The feedback timer must not retain a retired code block.
            auto *ref = new GWeakRef;
            g_weak_ref_init(ref, copy);
            g_timeout_add_full(
                G_PRIORITY_DEFAULT, 1200,
                [](gpointer data) -> gboolean {
                    g_autoptr(GtkButton) button = GTK_BUTTON(g_weak_ref_get(static_cast<GWeakRef *>(data)));
                    if (button)
                        gtk_button_set_label(button, "Copy");
                    return G_SOURCE_REMOVE;
                },
                ref,
                [](gpointer data) {
                    auto *ref = static_cast<GWeakRef *>(data);
                    g_weak_ref_clear(ref);
                    delete ref;
                });
        }
    });
    add(card, code_text(block, budget));
    return card;
}
} // namespace

GtkWidget *render(const Blocks &blocks) {
    auto *body = styled(column(0), "temper-md");
    install_style(gtk_widget_get_display(body));
    size_t budget = 32;
    bool in_list = false;
    for (const auto &block : blocks) {
        GtkWidget *w{};
        bool item = false;
        switch (block.kind) {
        case Kind::Paragraph:
            w = prose(block.text);
            break;
        case Kind::Heading:
            w = styled(prose(block.text), "md-heading");
            styled(w, ("md-h" + std::to_string(std::clamp(block.level, 1, 6))).c_str());
            break;
        case Kind::Rule:
            w = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
            break;
        case Kind::Quote:
            w = styled(prose(block.text), "md-quote");
            break;
        case Kind::Ordered:
        case Kind::Task:
        case Kind::Bullet: {
            item = true;
            w = row(8);
            gtk_widget_set_margin_start(w, 6);
            auto marker = block.kind == Kind::Ordered  ? block.info
                          : block.kind == Kind::Bullet ? "•"
                          : block.checked              ? "☑"
                                                       : "☐";
            auto *prefix = add(w, label(marker, block.checked ? "md-done" : "md-marker"));
            gtk_widget_set_valign(prefix, GTK_ALIGN_START);
            gtk_widget_set_margin_top(prefix, 2);
            gtk_widget_set_size_request(prefix, 20, -1);
            gtk_label_set_xalign(GTK_LABEL(prefix), .5);
            add(w, prose(block.text));
            break;
        }
        case Kind::Table:
            w = table(block);
            break;
        case Kind::Code:
            w = code_card(block, budget);
            break;
        }
        if (gtk_widget_get_first_child(body))
            gtk_widget_set_margin_top(w, item && in_list ? 3 : block.kind == Kind::Heading ? 18 : 11);
        in_list = item;
        add(body, w);
    }
    return body;
}
} // namespace temper::local::markdown
