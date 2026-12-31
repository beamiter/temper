#include "preview_position.hpp"
#include <cassert>
#include <cmath>
#include <gtksourceview/gtksource.h>
#include <string>

namespace {
using temper::local::PreviewPosition;

void wait_for(const char *step, auto ready) {
    auto until = g_get_monotonic_time() + 8 * G_USEC_PER_SEC;
    while (!ready()) {
        if (g_get_monotonic_time() >= until)
            g_error("Preview position timed out waiting for %s", step);
        g_main_context_iteration(nullptr, false);
        g_usleep(1000);
    }
}

void exercise(bool wrap) {
    auto *window = GTK_WINDOW(gtk_window_new());
    auto *pane = gtk_scrolled_window_new();
    auto *w = gtk_source_view_new();
    auto *view = GTK_TEXT_VIEW(w);
    gtk_text_view_set_editable(view, false);
    gtk_text_view_set_top_margin(view, 9);
    gtk_text_view_set_wrap_mode(view, wrap ? GTK_WRAP_WORD_CHAR : GTK_WRAP_NONE);
    gtk_source_view_set_show_line_numbers(GTK_SOURCE_VIEW(w), !wrap);
    gtk_window_set_default_size(window, 530, 250);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(pane), w);
    gtk_window_set_child(window, pane);
    auto *v = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(view));
    auto *h = gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(view));
    auto *buffer = gtk_text_view_get_buffer(view);
    auto pending = [&] { return g_object_get_data(G_OBJECT(w), "temper-reading-position"); };
    std::string text;
    for (int i = 1; i <= 500; ++i)
        text += i == 400 ? std::string(1200, 'x') + "\n" : "short\n";
    gtk_text_buffer_set_text(buffer, text.c_str(), -1);
    gtk_window_present(window);

    auto top = [&] {
        GtkTextIter it;
        int y;
        assert(gtk_text_buffer_get_iter_at_line(buffer, &it, 399));
        gtk_text_view_get_line_yrange(view, &it, &y, nullptr);
        return y;
    };
    auto position = [&](double dy, double x) {
        GdkRectangle rect;
        GtkTextIter first;
        int y;
        gtk_text_view_get_visible_rect(view, &rect);
        gtk_text_view_get_line_at_y(view, &first, rect.y, &y);
        return !pending() && gtk_text_iter_get_line(&first) == 399 &&
               std::abs(gtk_adjustment_get_value(v) - y - dy) < .01 &&
               std::abs(gtk_adjustment_get_value(h) - x) < .01;
    };
    double dy = wrap ? 84.25 : 12.25;
    double x = wrap ? 0 : 156.75;
    auto laid_out = [&] {
        return gtk_widget_get_mapped(w) && gtk_adjustment_get_page_size(v) > 0 && top() > 0 &&
               gtk_adjustment_get_upper(v) > top() + dy + gtk_adjustment_get_page_size(v) &&
               (wrap || gtk_adjustment_get_upper(h) > x + gtk_adjustment_get_page_size(h));
    };
    wait_for("initial layout", laid_out);
    gtk_adjustment_set_value(v, top() + dy);
    gtk_adjustment_set_value(h, x);
    wait_for("initial scroll to line 400", [&] { return position(dy, x); });

    auto replace = [&](const std::string &next) {
        PreviewPosition p;
        p.capture(view);
        gtk_widget_set_visible(w, false);
        gtk_text_buffer_set_text(buffer, next.c_str(), -1);
        gtk_widget_set_visible(w, true);
        p.restore(view);
        // p need not outlive the layout or the view.
    };
    // Change the first row's height and the gutter, then repeat. Fractional
    // pixels, horizontal offsets and the row within a wrapped line survive.
    text.replace(0, 5, std::string(800, 'q'));
    text.append(700, '\n');
    replace(text);
    wait_for("line 400 after reflow", [&] { return position(dy, x); });
    replace(text + "another\n");
    wait_for("line 400 after another reload", [&] { return position(dy, x); });

    // A short replacement clamps to the end, including the final empty row.
    replace(std::string(25, '\n'));
    wait_for("end of shortened file", [&] {
        return !pending() && gtk_adjustment_get_value(v) > 0 &&
               gtk_adjustment_get_value(v) == gtk_adjustment_get_upper(v) - gtk_adjustment_get_page_size(v) &&
               gtk_adjustment_get_value(h) == 0;
    });

    replace(text);
    PreviewPosition{}.cancel(view);
    wait_for("layout of re-expanded file", laid_out);
    gtk_adjustment_set_value(v, top() + dy);
    replace(text + "tail");
    PreviewPosition{}.cancel(view);
    gtk_adjustment_set_value(v, 0);
    wait_for("layout after cancellation", laid_out);
    assert(gtk_adjustment_get_value(v) == 0);

    // A detached view can survive its window. It must not retain a pending
    // scroll request that could run on a later map.
    replace(text);
    g_object_ref(w);
    assert(pending());
    gtk_window_destroy(window);
    assert(!pending());
    g_object_unref(w);
}
} // namespace

int main() {
    if (!gtk_init_check())
        return 0;
    gtk_source_init();
    g_object_set(gtk_settings_get_default(), "gtk-enable-animations", false, nullptr);
    exercise(false);
    exercise(true);
}
