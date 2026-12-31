#include "preview_image.hpp"
#include "ui.hpp"
#include <algorithm>
#include <cmath>

namespace temper::local {
namespace {
void install_grid(GdkDisplay *display) {
    constexpr auto key = "temper-preview-image-style";
    if (g_object_get_data(G_OBJECT(display), key))
        return;
    auto *css = gtk_css_provider_new();
    gtk_css_provider_load_from_string(css, R"CSS(
.temper-preview-image { background-color: #101720; }
.temper-preview-image.grid {
    background-color: #1a2330;
    background-image: linear-gradient(45deg,#304055 25%,transparent 25%),
                      linear-gradient(-45deg,#304055 25%,transparent 25%),
                      linear-gradient(45deg,transparent 75%,#304055 75%),
                      linear-gradient(-45deg,transparent 75%,#304055 75%);
    background-size: 16px 16px;
    background-position: 0 0, 0 8px, 8px -8px, -8px 0;
}
)CSS");
    gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(css),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
    g_object_unref(css);
    g_object_set_data(G_OBJECT(display), key, GINT_TO_POINTER(1));
}
} // namespace

void PreviewImage::zoom(unsigned index) {
    if (!texture)
        return;
    gtk_widget_remove_css_class(presets[level], "suggested-action");
    level = index;
    gtk_widget_add_css_class(presets[level], "suggested-action");

    auto percent = levels[level];
    auto policy = percent ? GTK_POLICY_AUTOMATIC : GTK_POLICY_NEVER;
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), policy, policy);
    gtk_picture_set_can_shrink(GTK_PICTURE(picture), !percent);
    // Scale the existing texture, not a newly allocated 400% pixbuf. A
    // paintable with its own intrinsic size also permits zooming below 100%.
    int width = gdk_texture_get_width(texture.get()), height = gdk_texture_get_height(texture.get());
    float factor = (percent ? percent : 100) / (100.f * gtk_widget_get_scale_factor(picture));
    graphene_rect_t rect;
    graphene_rect_init(&rect, 0, 0, std::max(1.f, std::round(width * factor)),
                       std::max(1.f, std::round(height * factor)));
    auto *snapshot = gtk_snapshot_new();
    if (percent >= 200)
        gtk_snapshot_append_scaled_texture(snapshot, texture.get(), GSK_SCALING_FILTER_NEAREST, &rect);
    else
        gtk_snapshot_append_texture(snapshot, texture.get(), &rect);
    auto *paintable = gtk_snapshot_free_to_paintable(snapshot, &rect.size);
    gtk_picture_set_paintable(GTK_PICTURE(picture), paintable);
    g_object_unref(paintable);
    if (report)
        report(std::to_string(width) + " × " + std::to_string(height) + "   ·   " +
               (percent ? std::to_string(percent) + "%" : "Fit"));
}

void PreviewImage::step(bool in) {
    // Fit is adaptive. Its first step goes to actual size or 75%.
    if (!level)
        zoom(in ? 4 : 3);
    else if (!in)
        zoom(level - 1);
    else if (level + 1 < std::size(levels))
        zoom(level + 1);
}

bool PreviewImage::key(guint key, GdkModifierType mod) {
    auto mods = mod & gtk_accelerator_get_default_mod_mask();
    if (!texture || (mods && mods != GDK_SHIFT_MASK))
        return false;
    switch (key) {
    case GDK_KEY_plus:
    case GDK_KEY_equal:
    case GDK_KEY_KP_Add:
        step(true);
        break;
    case GDK_KEY_minus:
    case GDK_KEY_KP_Subtract:
        step(false);
        break;
    case GDK_KEY_0:
    case GDK_KEY_KP_0:
        zoom(0);
        break;
    default:
        return false;
    }
    return true;
}

void PreviewImage::set(GdkPixbuf *image) {
    bool reset = !texture;
    int width = image ? gdk_pixbuf_get_width(image) : 0;
    int height = image ? gdk_pixbuf_get_height(image) : 0;
    if (width < 1 || height < 1 || width > 4096 || height > 4096 || width * height > 4194304) {
        texture.reset();
        gtk_picture_set_paintable(GTK_PICTURE(picture), nullptr);
        gtk_widget_set_sensitive(tools, false);
        if (image && report)
            report("Unsupported or oversized image (4 megapixels maximum).");
        return;
    }
    texture.reset(gdk_texture_new_for_pixbuf(image));
    gtk_widget_set_sensitive(tools, true);
    zoom(reset ? 0 : level);
}

void PreviewImage::build(std::function<void(const std::string &)> status) {
    report = std::move(status);
    scroll = ui::styled(gtk_scrolled_window_new(), "temper-preview-image");
    install_grid(gtk_widget_get_display(scroll));
    picture = gtk_picture_new();
    gtk_picture_set_content_fit(GTK_PICTURE(picture), GTK_CONTENT_FIT_SCALE_DOWN);
    auto *pane = GTK_SCROLLED_WINDOW(scroll);
    gtk_scrolled_window_set_child(pane, picture);
    g_signal_connect(picture, "notify::scale-factor",
                     G_CALLBACK(+[](GtkWidget *w, GParamSpec *, PreviewImage *self) {
                         if (gtk_widget_get_root(w))
                             self->zoom(self->level);
                     }),
                     this);

    tools = ui::row(4);
    gtk_widget_set_sensitive(tools, false);
    ui::add(tools, ui::button("−", [this] { step(false); }, "Zoom out   −"));
    for (unsigned i = 0; i < std::size(levels); ++i) {
        auto title = i ? std::to_string(levels[i]) + "%" : "Fit";
        presets[i] = ui::add(tools, ui::button(title, [this, i] { zoom(i); }));
    }
    gtk_widget_set_tooltip_text(presets[0], "Fit image   0");
    gtk_widget_set_tooltip_text(presets[4], "Actual size");
    ui::add(tools, ui::button("+", [this] { step(true); }, "Zoom in   +"));
    auto *grid = ui::add(tools, gtk_toggle_button_new_with_label("Grid"));
    gtk_widget_set_tooltip_text(grid, "Show a checkerboard behind transparent pixels");
    ui::connect(grid, "toggled", [this, grid] {
        if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(grid)))
            gtk_widget_add_css_class(scroll, "grid");
        else
            gtk_widget_remove_css_class(scroll, "grid");
    });
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(grid), true);

    auto *wheel = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_VERTICAL);
    gtk_event_controller_set_propagation_phase(wheel, GTK_PHASE_CAPTURE);
    g_signal_connect(
        wheel, "scroll",
        G_CALLBACK(+[](GtkEventControllerScroll *w, double, double y, PreviewImage *self) -> gboolean {
            if (!self->texture || !y ||
                !(gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(w)) & GDK_CONTROL_MASK))
                return false;
            self->step(y < 0);
            return true;
        }),
        this);
    gtk_widget_add_controller(scroll, wheel);

    // The viewport is stationary during a pan. Its controllers also exclude
    // the scrollbars, so double-clicking the trough never changes the zoom.
    auto *viewport = gtk_scrolled_window_get_child(pane);
    auto *drag = gtk_gesture_drag_new();
    g_signal_connect(drag, "drag-begin",
                     G_CALLBACK(+[](GtkGestureDrag *, double, double, PreviewImage *self) {
                         auto *s = GTK_SCROLLED_WINDOW(self->scroll);
                         self->moved = false;
                         self->drag_x = gtk_adjustment_get_value(gtk_scrolled_window_get_hadjustment(s));
                         self->drag_y = gtk_adjustment_get_value(gtk_scrolled_window_get_vadjustment(s));
                     }),
                     this);
    g_signal_connect(drag, "drag-update",
                     G_CALLBACK(+[](GtkGestureDrag *, double x, double y, PreviewImage *self) {
                         if (!self->moved && !gtk_drag_check_threshold(self->scroll, 0, 0, int(x), int(y)))
                             return;
                         self->moved = true;
                         auto *s = GTK_SCROLLED_WINDOW(self->scroll);
                         gtk_adjustment_set_value(gtk_scrolled_window_get_hadjustment(s), self->drag_x - x);
                         gtk_adjustment_set_value(gtk_scrolled_window_get_vadjustment(s), self->drag_y - y);
                     }),
                     this);
    gtk_widget_add_controller(viewport, GTK_EVENT_CONTROLLER(drag));
    auto *click = gtk_gesture_click_new();
    g_signal_connect(click, "released",
                     G_CALLBACK(+[](GtkGestureClick *, int count, double, double, PreviewImage *self) {
                         if (count == 2 && !self->moved)
                             self->zoom(self->level ? 0 : 4);
                     }),
                     this);
    gtk_widget_add_controller(viewport, GTK_EVENT_CONTROLLER(click));
    gtk_gesture_group(click, drag);
}
} // namespace temper::local
