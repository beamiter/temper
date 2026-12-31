#include "preview_image.hpp"
#include <cassert>
#include <cmath>

using namespace std;
namespace {
GtkWidget *button(GtkWidget *tools, const string &name) {
    for (auto *w = gtk_widget_get_first_child(tools); w; w = gtk_widget_get_next_sibling(w))
        if (GTK_IS_BUTTON(w) && name == gtk_button_get_label(GTK_BUTTON(w)))
            return w;
    assert(false);
    return nullptr;
}

void gestures(GtkScrolledWindow *pane) {
    g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(gtk_scrolled_window_get_child(pane));
    GtkGestureClick *click{};
    GtkGestureDrag *drag{};
    for (guint i = 0; i < g_list_model_get_n_items(controllers); ++i) {
        auto *obj = g_list_model_get_item(controllers, i);
        if (GTK_IS_GESTURE_CLICK(obj))
            click = GTK_GESTURE_CLICK(obj);
        if (GTK_IS_GESTURE_DRAG(obj))
            drag = GTK_GESTURE_DRAG(obj);
        g_object_unref(obj);
    }
    assert(click && drag);
    auto *x = gtk_scrolled_window_get_hadjustment(pane);
    auto *y = gtk_scrolled_window_get_vadjustment(pane);
    gtk_adjustment_configure(x, 80, 0, 1000, 1, 10, 200);
    gtk_adjustment_configure(y, 40, 0, 900, 1, 10, 150);
    g_signal_emit_by_name(drag, "drag-begin", 120., 100.);
    g_signal_emit_by_name(drag, "drag-update", -80., -60.);
    assert(gtk_adjustment_get_value(x) == 160 && gtk_adjustment_get_value(y) == 100);
    g_signal_emit_by_name(click, "released", 2, 40., 40.);
    assert(gtk_adjustment_get_value(x) == 160); // a drag cannot switch to Fit
    g_signal_emit_by_name(drag, "drag-begin", 40., 40.);
    g_signal_emit_by_name(click, "released", 2, 40., 40.);
    GtkPolicyType horizontal{};
    gtk_scrolled_window_get_policy(pane, &horizontal, nullptr);
    assert(horizontal == GTK_POLICY_NEVER);
    g_signal_emit_by_name(click, "released", 2, 40., 40.);
}
} // namespace

int main() {
    if (!gtk_init_check())
        return 0;
    temper::local::PreviewImage image;
    string message;
    image.build([&](const string &s) { message = s; });
    assert(!gtk_widget_get_parent(image.tools) && !gtk_widget_get_parent(image.scroll));
    auto *parent = gtk_window_new();
    auto *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_window_set_child(GTK_WINDOW(parent), box);
    gtk_box_append(GTK_BOX(box), image.tools);
    gtk_box_append(GTK_BOX(box), image.scroll);
    auto *pane = GTK_SCROLLED_WINDOW(image.scroll);
    auto *picture = GTK_PICTURE(gtk_viewport_get_child(GTK_VIEWPORT(gtk_scrolled_window_get_child(pane))));
    assert(!image.key(GDK_KEY_plus, {}));
    auto *pix = gdk_pixbuf_new(GDK_COLORSPACE_RGB, true, 8, 800, 600);
    gdk_pixbuf_fill(pix, 0x55667780);
    image.set(pix);
    g_object_unref(pix);
    auto check = [&](int percent) {
        auto label = percent ? to_string(percent) + "%" : "Fit";
        assert(message == "800 × 600   ·   " + label);
        assert(gtk_widget_has_css_class(button(image.tools, label), "suggested-action"));
        assert(gtk_picture_get_can_shrink(picture) == !percent);
        auto *paint = gtk_picture_get_paintable(picture);
        auto factor = (percent ? percent : 100) / (100. * gtk_widget_get_scale_factor(GTK_WIDGET(picture)));
        assert(gdk_paintable_get_intrinsic_width(paint) == round(800 * factor));
        assert(gdk_paintable_get_intrinsic_height(paint) == round(600 * factor));
    };
    auto press = [&](const string &name) { g_signal_emit_by_name(button(image.tools, name), "clicked"); };
    check(0);
    assert(gtk_widget_has_css_class(image.scroll, "grid"));
    press("Grid");
    assert(!gtk_widget_has_css_class(image.scroll, "grid"));
    assert(!image.key(GDK_KEY_plus, GDK_CONTROL_MASK) && !image.key(GDK_KEY_a, {}));
    assert(image.key(GDK_KEY_KP_Subtract, {}));
    check(75);
    for (int n : {50, 25, 0}) {
        press("−");
        check(n);
    }
    assert(image.key(GDK_KEY_plus, GDK_SHIFT_MASK));
    check(100);
    for (int n : {125, 150, 200, 400, 400}) {
        assert(image.key(GDK_KEY_KP_Add, {}));
        check(n);
    }
    assert(image.key(GDK_KEY_KP_0, {}));
    check(0);
    press("+");
    check(100);
    assert(image.key(GDK_KEY_minus, {}));
    check(75);
    assert(image.key(GDK_KEY_equal, {}));
    check(100);
    press("200%");
    check(200);
    gestures(pane);
    check(100);
    assert(image.key(GDK_KEY_0, {}));
    check(0);
    assert(!gtk_widget_has_css_class(image.scroll, "grid"));
    image.set(nullptr);
    assert(!gtk_picture_get_paintable(picture) && !image.key(GDK_KEY_KP_Add, {}));
    auto *wide = gdk_pixbuf_new(GDK_COLORSPACE_RGB, false, 8, 4097, 1);
    image.set(wide);
    g_object_unref(wide);
    assert(!gtk_picture_get_paintable(picture) && !gtk_widget_is_sensitive(image.tools));
    assert(message.find("oversized") != string::npos);
    gtk_window_destroy(GTK_WINDOW(parent));
}
