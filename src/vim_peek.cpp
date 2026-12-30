#include "vim_peek.hpp"
#include "diff_view.hpp"
#include "file_access.hpp"
#include <algorithm>
#include <charconv>

namespace temper::vim {
using namespace std;

Peek decode_peek(int line, string_view data) {
    auto invalid = [] { return Peek{"Invalid source preview from Vim."}; };
    if (data.size() > 38 * 1024 || line < 1)
        return invalid();
    auto read = [&](char separator) -> int {
        size_t stop = data.find(separator);
        if (!stop || stop > 10 || data[0] == '-')
            return -1;
        int number;
        auto end = data.data() + stop;
        auto [p, rc] = from_chars(data.data(), end, number);
        if (rc != errc{} || p != end)
            return -1;
        data.remove_prefix(stop + 1);
        return number;
    };
    auto modified = read(' ');
    auto first = read(' ');
    if (modified < 0 || modified > 1 || first != max(1, line - 4) || read(' ') != line)
        return invalid();
    Peek out{{}, first, line, bool(modified)};
    while (!data.empty()) {
        int n = read(':');
        if (n < 0 || n > 4096 || size_t(n) > data.size() || out.lines.size() > size_t(line - first + 4) ||
            out.lines.size() > size_t(G_MAXINT - first))
            return invalid();
        auto value = data.substr(0, n);
        if (!g_utf8_validate(value.data(), value.size(), nullptr))
            return invalid();
        for (auto *p = value.data(); p < value.data() + value.size(); p = g_utf8_next_char(p))
            if (*p != '\t' && local::unsafe(g_utf8_get_char(p)))
                return invalid();
        out.lines.emplace_back(value);
        data.remove_prefix(n);
    }
    if (out.lines.size() <= size_t(line - first))
        return invalid();
    return out;
}

void show_peek(GtkWindow *parent, const Target &item, const Peek &result, function<void()> jump,
               function<void()> diff) {
    using namespace ui;
    auto *panel = pad(column(10), 14);
    auto *window = dialog(parent, "Source preview", 770, 375, panel);
    auto *header = add(panel, row(8));
    auto *title = add(header, expand(label(item.path, "heading")));
    gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_MIDDLE);
    gtk_widget_set_tooltip_text(title, item.path.c_str());
    add(header,
        label(result.modified ? "Unsaved buffer" : "Vim buffer", result.modified ? "accent" : "caption"));
    if (!item.text.empty())
        add(panel, label(item.text));
    auto *view = diff_view(panel);
    auto *buffer = gtk_text_view_get_buffer(view);
    const size_t width = to_string(result.first + int(result.lines.size() - 1)).size();
    string text;
    for (size_t i = 0; i < result.lines.size(); ++i) {
        auto number = to_string(result.first + int(i));
        if (i)
            text += '\n';
        text += string(width - number.size(), ' ') + number + "   " + result.lines[i];
    }
    gtk_text_buffer_set_text(buffer, text.data(), text.size());
    GtkTextIter at;
    gtk_text_buffer_get_start_iter(buffer, &at);
    for (size_t i = 0; i < result.lines.size(); ++i) {
        auto begin = at;
        gtk_text_iter_forward_chars(&at, width + 3);
        gtk_text_buffer_apply_tag_by_name(buffer, "number", &begin, &at);
        gtk_text_iter_forward_line(&at);
        if (result.first + int(i) == result.line)
            gtk_text_buffer_apply_tag_by_name(buffer, "current", &begin, &at);
    }
    auto *bar = add(panel, row());
    add(bar,
        expand(label("Line " + to_string(result.line) + "   ·   Read only   ·   Esc to return", "caption")));
    auto action = [bar, window](const char *title, Action fn) {
        return add(bar, button(title, [window, fn = std::move(fn)] {
                       gtk_window_destroy(window);
                       fn();
                   }));
    };
    if (diff)
        action("View diff", std::move(diff));
    action("Go to line", std::move(jump));
    gtk_window_present(window);
}
} // namespace temper::vim
