#pragma once
#include "ui.hpp"
#include <algorithm>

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
    gtk_text_buffer_create_tag(buffer, "number", "foreground", "#9caec5", nullptr);
    gtk_text_buffer_create_tag(buffer, "commit", "foreground", "#8cc4ff", nullptr);
    gtk_text_buffer_create_tag(buffer, "suffix", "invisible", true, nullptr);
    auto *scroller = add(box, scroll(GTK_WIDGET(view)));
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    return view;
}

// Replacing the buffer can race GTK's deferred scroll-to-mark animation
// while the first layout is pending. Start at the origin without scheduling
// a scroll against the previous allocation.
inline void reset_diff_position(GtkTextView *view) {
    auto *buffer = gtk_text_view_get_buffer(view);
    GtkTextIter first;
    gtk_text_buffer_get_start_iter(buffer, &first);
    gtk_text_buffer_place_cursor(buffer, &first);
    auto *scroll = GTK_SCROLLABLE(view);
    for (auto *axis : {gtk_scrollable_get_hadjustment(scroll), gtk_scrollable_get_vadjustment(scroll)})
        gtk_adjustment_set_value(axis, gtk_adjustment_get_lower(axis));
}

inline void display_blame(GtkTextBuffer *buffer, const std::string &text) {
    // Retain the full ids in the buffer but leave room for the source.
    // Only the numeric line and the fixed-width id form the prefix.
    auto rows = std::count(text.begin(), text.end(), '\n');
    std::string aligned;
    const int width = int(std::to_string(rows).size());
    int line = 0;
    for (size_t start = 0; start < text.size();) {
        auto end = text.find('\n', start);
        if (end == std::string::npos)
            break;
        aligned.append(width - std::to_string(++line).size(), ' ');
        aligned.append(text, start, end + 1 - start);
        start = end + 1;
    }
    gtk_text_buffer_set_text(buffer, aligned.data(), aligned.size());
    GtkTextIter at;
    gtk_text_buffer_get_start_iter(buffer, &at);
    while (!gtk_text_iter_is_end(&at)) {
        auto begin = at;
        gtk_text_iter_forward_chars(&at, width + 2);
        gtk_text_buffer_apply_tag_by_name(buffer, "number", &begin, &at);
        begin = at;
        gtk_text_iter_forward_chars(&at, 10);
        gtk_text_buffer_apply_tag_by_name(buffer, "commit", &begin, &at);
        begin = at;
        gtk_text_iter_forward_chars(&at, 30);
        gtk_text_buffer_apply_tag_by_name(buffer, "suffix", &begin, &at);
        gtk_text_iter_forward_line(&at);
    }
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
