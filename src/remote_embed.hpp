#pragma once
#include <gtk/gtk.h>
#include <string>

#if defined(GDK_WINDOWING_X11) && defined(__ELF__) && defined(__GNUC__)
#include <gdk/x11/gdkx.h>
// GTK4 has no GtkSocket. Use the same Xlib already loaded by an X11 GTK build,
// keeping embedding optional on systems without that backend.
#pragma weak XCreateSimpleWindow
#pragma weak XMapWindow
#pragma weak XMoveResizeWindow
#pragma weak XDestroyWindow

G_GNUC_BEGIN_IGNORE_DEPRECATIONS
namespace temper {
class RemoteEmbed {
    GtkWidget *area = nullptr;
    GdkFrameClock *clock = nullptr;
    gulong painted = 0;
    GdkDisplay *display = nullptr;
    ::Window child = 0;
    GdkRectangle bounds{};

    void position() {
        auto *native = gtk_widget_get_native(area);
        graphene_rect_t rect;
        if (!native || !gtk_widget_get_mapped(area) ||
            !gtk_widget_compute_bounds(area, GTK_WIDGET(native), &rect))
            return;
        double dx, dy;
        gtk_native_get_surface_transform(native, &dx, &dy);
        int scale = gtk_widget_get_scale_factor(area);
        GdkRectangle next{int((rect.origin.x - dx) * scale), int((rect.origin.y - dy) * scale),
                          int(rect.size.width * scale), int(rect.size.height * scale)};
        if (next.width <= 0 || next.height <= 0 || gdk_rectangle_equal(&next, &bounds))
            return;
        auto *x = gdk_x11_display_get_xdisplay(display);
        XMoveResizeWindow(x, child, next.x, next.y, next.width, next.height);
        if (!bounds.width)
            XMapWindow(x, child);
        bounds = next;
        gdk_display_flush(display);
    }

  public:
    ~RemoteEmbed() { close(); }
    static bool available(GtkWidget *widget) {
        return GDK_IS_X11_DISPLAY(gtk_widget_get_display(widget)) && XCreateSimpleWindow &&
               XMoveResizeWindow && XMapWindow && XDestroyWindow;
    }
    bool open(GtkWidget *widget) {
        auto *native = gtk_widget_get_native(widget);
        auto *surface = native ? gtk_native_get_surface(native) : nullptr;
        if (!available(widget) || !surface || !GDK_IS_X11_SURFACE(surface))
            return false;
        display = gdk_surface_get_display(surface);
        auto *x = gdk_x11_display_get_xdisplay(display);
        // Reserve only the viewer's rectangle, never the whole control window.
        gdk_x11_display_error_trap_push(display);
        child = XCreateSimpleWindow(x, gdk_x11_surface_get_xid(surface), 0, 0, 640, 360, 0, 0, 0);
        if (gdk_x11_display_error_trap_pop(display) || !child) {
            child = 0;
            return false;
        }
        // The helper opens another X connection. The trap's round trip above
        // ensures this XID already exists when the helper is started.
        area = widget;
        clock = GDK_FRAME_CLOCK(g_object_ref(gdk_surface_get_frame_clock(surface)));
        painted = g_signal_connect(clock, "after-paint", G_CALLBACK(+[](GdkFrameClock *, gpointer data) {
                                       static_cast<RemoteEmbed *>(data)->position();
                                   }),
                                   this);
        return true;
    }
    std::string xid() const { return std::to_string(child); }
    void close() {
        if (!child)
            return;
        g_signal_handler_disconnect(clock, painted);
        g_clear_object(&clock);
        // The parent may already have destroyed all of its X11 children.
        if (!gdk_display_is_closed(display)) {
            gdk_x11_display_error_trap_push(display);
            XDestroyWindow(gdk_x11_display_get_xdisplay(display), child);
            gdk_x11_display_error_trap_pop_ignored(display);
            gdk_display_flush(display);
        }
        child = 0;
        bounds = {};
    }
};
} // namespace temper
G_GNUC_END_IGNORE_DEPRECATIONS
#else
namespace temper {
struct RemoteEmbed {
    static bool available(GtkWidget *) { return false; }
    bool open(GtkWidget *) { return false; }
    std::string xid() const { return {}; }
    void close() {}
};
} // namespace temper
#endif
