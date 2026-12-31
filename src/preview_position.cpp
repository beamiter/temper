#include "preview_position.hpp"
#include <algorithm>
#include <utility>

namespace temper::local {
namespace {
constexpr auto pending = "temper-reading-position";

void stop(GtkWidget *view) {
    if (auto id = GPOINTER_TO_UINT(g_object_steal_data(G_OBJECT(view), pending)))
        gtk_widget_remove_tick_callback(view, id);
}

void watch_input(GtkWidget *view) {
    // Observe the scroller too, so dragging its scrollbars also takes priority.
    constexpr auto installed = "temper-reading-input";
    if (g_object_get_data(G_OBJECT(view), installed))
        return;
    auto *pane = gtk_widget_get_ancestor(view, GTK_TYPE_SCROLLED_WINDOW);
    auto *events = gtk_event_controller_legacy_new();
    gtk_event_controller_set_propagation_phase(events, GTK_PHASE_CAPTURE);
    g_signal_connect_object(
        events, "event",
        G_CALLBACK(+[](GtkEventControllerLegacy *, GdkEvent *event, GtkWidget *view) -> gboolean {
            auto type = gdk_event_get_event_type(event);
            if (type == GDK_SCROLL || type == GDK_BUTTON_PRESS || type == GDK_TOUCH_BEGIN ||
                type == GDK_KEY_PRESS)
                stop(view);
            return GDK_EVENT_PROPAGATE;
        }),
        view, G_CONNECT_DEFAULT);
    gtk_widget_add_controller(pane ? pane : view, events);
    g_signal_connect(view, "notify::root", G_CALLBACK(+[](GtkWidget *w, GParamSpec *, gpointer) {
                         if (!gtk_widget_get_root(w))
                             stop(w);
                     }),
                     nullptr);
    g_object_set_data(G_OBJECT(view), installed, GINT_TO_POINTER(1));
}

// GTK owns this short-lived callback. It never references the preview owner
// or keeps a buffer iterator across changes to the document or its layout.
struct Restore {
    int line;
    double horizontal, offset;
    int top = -1, height = 0, frames = 0;
    double page = 0;

    bool retry(GtkTextView *view) {
        auto *v = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(view));
        auto *h = gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(view));
        auto *buffer = gtk_text_view_get_buffer(view);
        if (!v || !h || ++frames > 30)
            return false;
        GtkTextIter it;
        gtk_text_buffer_get_iter_at_line(buffer, &it,
                                         std::min(line, gtk_text_buffer_get_line_count(buffer) - 1));
        int y, size;
        gtk_text_view_get_line_yrange(view, &it, &y, &size);
        double visible = gtk_adjustment_get_page_size(v);
        // Allocation follows the tick. Wait for a stable row and viewport
        // before positioning, especially when wrapping or the gutter changed.
        bool ready = size > 0 && visible > 1 && y + size <= gtk_adjustment_get_upper(v) && y == top &&
                     height == size && page == visible;
        top = y;
        height = size;
        page = visible;
        if (!ready)
            return true;
        double last = size - 1 + gtk_text_view_get_top_margin(view);
        gtk_adjustment_set_value(v, y + std::min(offset, last));
        gtk_adjustment_set_value(h, horizontal);
        return false;
    }
};
} // namespace

void PreviewPosition::capture(GtkTextView *view) {
    cancel(view);
    auto *v = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(view));
    auto *h = gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(view));
    if (!v || !h)
        return;
    GdkRectangle rect;
    gtk_text_view_get_visible_rect(view, &rect);
    GtkTextIter first;
    int top;
    gtk_text_view_get_line_at_y(view, &first, rect.y, &top);
    line = gtk_text_iter_get_line(&first);
    horizontal = gtk_adjustment_get_value(h);
    // Preserve subpixel scroll and top margin in adjustment coordinates.
    offset = gtk_adjustment_get_value(v) - top;
}

void PreviewPosition::restore(GtkTextView *view) {
    if (line < 0)
        return;
    auto *w = GTK_WIDGET(view);
    stop(w);
    watch_input(w);
    auto id = gtk_widget_add_tick_callback(
        w,
        [](GtkWidget *widget, GdkFrameClock *, gpointer data) -> gboolean {
            if (static_cast<Restore *>(data)->retry(GTK_TEXT_VIEW(widget)))
                return G_SOURCE_CONTINUE;
            g_object_set_data(G_OBJECT(widget), pending, nullptr);
            return G_SOURCE_REMOVE;
        },
        new Restore{std::exchange(line, -1), horizontal, offset},
        [](gpointer data) { delete static_cast<Restore *>(data); });
    g_object_set_data(G_OBJECT(w), pending, GUINT_TO_POINTER(id));
}

void PreviewPosition::cancel(GtkTextView *view) {
    line = -1;
    stop(GTK_WIDGET(view));
}
} // namespace temper::local
