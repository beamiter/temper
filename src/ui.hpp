#pragma once
#include <functional>
#include <gtk/gtk.h>
#include <string>
#include <utility>

namespace temper::ui {
using Action = std::function<void()>;
inline void connect(GtkWidget *widget, const char *name, Action fn) {
    g_signal_connect_data(
        widget, name, G_CALLBACK(+[](GtkWidget *, gpointer data) {
            auto action = *static_cast<Action *>(data);
            action();
        }),
        new Action(std::move(fn)), [](gpointer data, GClosure *) { delete static_cast<Action *>(data); },
        G_CONNECT_DEFAULT);
}
inline void later(Action fn, unsigned delay = 0) {
    auto run = +[](gpointer p) -> gboolean {
        (*static_cast<Action *>(p))();
        return G_SOURCE_REMOVE;
    };
    auto cleanup = +[](gpointer p) { delete static_cast<Action *>(p); };
    g_timeout_add_full(G_PRIORITY_DEFAULT_IDLE, delay, run, new Action(std::move(fn)), cleanup);
}
inline GtkWidget *styled(GtkWidget *w, const char *style) {
    if (style)
        gtk_widget_add_css_class(w, style);
    return w;
}
inline GtkWidget *row(int gap = 6) {
    return gtk_box_new(GTK_ORIENTATION_HORIZONTAL, gap);
}
inline GtkWidget *column(int gap = 6) {
    return gtk_box_new(GTK_ORIENTATION_VERTICAL, gap);
}
inline GtkWidget *add(GtkWidget *parent, GtkWidget *w) {
    gtk_box_append(GTK_BOX(parent), w);
    return w;
}
inline void clear(GtkWidget *box) {
    while (auto *w = gtk_widget_get_first_child(box))
        gtk_box_remove(GTK_BOX(box), w);
}
inline void visible(GtkWidget *w, bool yes) {
    gtk_widget_set_visible(w, yes);
}
inline GtkWidget *expand(GtkWidget *w, bool vertical = false) {
    gtk_widget_set_hexpand(w, true);
    if (vertical)
        gtk_widget_set_vexpand(w, true);
    return w;
}
inline GtkWidget *pad(GtkWidget *w, int margin) {
    gtk_widget_set_margin_start(w, margin);
    gtk_widget_set_margin_end(w, margin);
    gtk_widget_set_margin_top(w, margin);
    gtk_widget_set_margin_bottom(w, margin);
    return w;
}
inline GtkWidget *label(const std::string &text, const char *style = nullptr) {
    auto *w = gtk_label_new(text.c_str());
    gtk_label_set_xalign(GTK_LABEL(w), 0);
    gtk_label_set_ellipsize(GTK_LABEL(w), PANGO_ELLIPSIZE_END);
    return styled(w, style);
}
inline GtkWidget *button(const std::string &title, Action fn, const char *tip = nullptr) {
    auto *w = gtk_button_new_with_label(title.c_str());
    connect(w, "clicked", std::move(fn));
    if (tip)
        gtk_widget_set_tooltip_text(w, tip);
    return w;
}
inline GtkWidget *icon(const char *name, const char *tip, Action fn) {
    auto *w = gtk_button_new_from_icon_name(name);
    connect(w, "clicked", std::move(fn));
    gtk_widget_set_tooltip_text(w, tip);
    return styled(w, "flat");
}
inline GtkWidget *scroll(GtkWidget *child) {
    auto *w = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(w), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(w), child);
    return expand(w, true);
}
inline GtkWindow *dialog(GtkWindow *parent, const char *title, int w, int h, GtkWidget *child) {
    auto *d = GTK_WINDOW(gtk_window_new());
    gtk_window_set_title(d, title);
    gtk_window_set_default_size(d, w, h);
    gtk_window_set_transient_for(d, parent);
    gtk_window_set_modal(d, true);
    gtk_window_set_destroy_with_parent(d, true);
    gtk_window_set_child(d, child);
    auto *keys = gtk_event_controller_key_new();
    g_signal_connect(
        keys, "key-pressed",
        G_CALLBACK(+[](GtkEventControllerKey *, guint key, guint, GdkModifierType, gpointer p) -> gboolean {
            if (key != GDK_KEY_Escape)
                return false;
            gtk_window_destroy(GTK_WINDOW(p));
            return true;
        }),
        d);
    gtk_widget_add_controller(GTK_WIDGET(d), keys);
    return d;
}
inline void copy(GtkWidget *widget, const std::string &text) {
    gdk_clipboard_set_text(gtk_widget_get_clipboard(widget), text.c_str());
}
inline std::string take(char *s) {
    std::string value = s ? s : "";
    g_free(s);
    return value;
}
} // namespace temper::ui
