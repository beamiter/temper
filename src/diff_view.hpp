#pragma once
#include "ui.hpp"

namespace temper::ui {
inline GtkTextView *diff_view(GtkWidget *box) {
    auto *view = GTK_TEXT_VIEW(gtk_text_view_new());
    gtk_text_view_set_editable(view, false);
    gtk_text_view_set_cursor_visible(view, false);
    gtk_text_view_set_monospace(view, true);
    gtk_text_view_set_left_margin(view, 10);
    gtk_text_view_set_top_margin(view, 8);
    gtk_text_view_set_bottom_margin(view, 8);
    auto *buffer = gtk_text_view_get_buffer(view);
    gtk_text_buffer_create_tag(buffer, "add", "foreground", "#90d9ad", nullptr);
    gtk_text_buffer_create_tag(buffer, "remove", "foreground", "#ff978c", nullptr);
    gtk_text_buffer_create_tag(buffer, "hunk", "foreground", "#8cc4ff", "weight", PANGO_WEIGHT_BOLD, nullptr);
    gtk_text_buffer_create_tag(buffer, "current", "paragraph-background", "#274461", nullptr);
    auto *scroller = add(box, scroll(GTK_WIDGET(view)));
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    return view;
}

inline void display_diff(GtkTextBuffer *buffer, const std::string &text) {
    gtk_text_buffer_set_text(buffer, text.data(), text.size());
    // Apply tags in runs, so a large addition stays a single GTK range.
    GtkTextIter line;
    gtk_text_buffer_get_start_iter(buffer, &line);
    while (!gtk_text_iter_is_end(&line)) {
        auto first = gtk_text_iter_get_char(&line);
        auto begin = line;
        while (gtk_text_iter_forward_line(&line) && gtk_text_iter_get_char(&line) == first) {
        }
        const char *tag = first == '+' ? "add" : first == '-' ? "remove" : first == '@' ? "hunk" : nullptr;
        if (tag)
            gtk_text_buffer_apply_tag_by_name(buffer, tag, &begin, &line);
    }
}
} // namespace temper::ui
