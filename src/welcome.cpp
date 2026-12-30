#include "wallpaper.hpp"
#include "window.hpp"

#include <algorithm>

namespace temper {
using namespace ui;
void Window::dismiss_welcome() {
    if (!welcome)
        return;
    preview_theme.clear();
    auto *overlay = welcome;
    welcome = preview_title = nullptr;
    gtk_overlay_remove_overlay(GTK_OVERLAY(workspace), overlay);
    gtk_widget_set_opacity(stack, 1.0);
    gtk_widget_grab_focus(active()->term->widget());
    gtk_widget_queue_draw(wall);
}

void Window::preview_wallpaper(std::string name) {
    if (!welcome)
        return;
    preview_theme = std::move(name);
    auto &show = preview_theme.empty() ? cfg.welcome_theme : preview_theme;
    gtk_label_set_text(GTK_LABEL(preview_title), wallpaper_title(show).c_str());
    gtk_widget_queue_draw(wall);
}

bool Window::welcome_key(guint key) {
    int step = 0;
    switch (key) {
    case GDK_KEY_Left:
        step = -1;
        break;
    case GDK_KEY_Right:
        step = 1;
        break;
    case GDK_KEY_Up:
        step = -6;
        break;
    case GDK_KEY_Down:
        step = 6;
        break;
    case GDK_KEY_Return:
    case GDK_KEY_KP_Enter:
        if (preview_theme.empty())
            return false;
        cfg.welcome_theme = preview_theme;
        cfg.workspace_wallpaper = true;
        preview_wallpaper({});
        save();
        return true;
    case GDK_KEY_Escape:
        if (preview_theme.empty())
            return false;
        preview_wallpaper({});
        return true;
    default:
        return false;
    }
    auto names = wallpaper_names();
    auto &current_theme = preview_theme.empty() ? cfg.welcome_theme : preview_theme;
    auto index = std::ranges::find(names, current_theme) - names.begin();
    preview_wallpaper(names[(index + step + names.size()) % names.size()]);
    return true;
}

void Window::show_welcome() {
    if (welcome || launch.safe)
        return;
    gtk_widget_set_opacity(stack, .08);
    welcome = styled(column(14), "welcome");
    gtk_widget_set_valign(welcome, GTK_ALIGN_CENTER);
    gtk_widget_set_halign(welcome, GTK_ALIGN_CENTER);
    gtk_overlay_add_overlay(GTK_OVERLAY(workspace), welcome);
    auto dismiss = [this] { dismiss_welcome(); };
    auto *head = add(welcome, row());
    add(head, expand(label("Temper", "title")));
    add(head, icon("window-close-symbolic", "Dismiss", dismiss));
    add(welcome, label("Start typing to use the shell.    Ctrl + Shift + P   opens commands.", "muted"));
    auto *choices = add(welcome, row(8));
    add(choices, expand(styled(button("Use this shell", dismiss), "suggested-action")));
    add(choices, expand(button("Connect over SSH", [this, dismiss] {
            dismiss();
            ssh();
        })));
    add(choices, expand(button("New shell", [this, dismiss] {
            dismiss();
            new_tab("shell");
        })));
    auto *line = add(welcome, row());
    add(line, expand(label("WALLPAPER", "sidehead")));
    add(line, label("↑ ↓ ← →   Preview     Enter   Save     Esc   Cancel", "caption"));
    preview_title = add(line, label(wallpaper_title(cfg.welcome_theme), "accent"));
    auto *grid = add(welcome, gtk_grid_new());
    gtk_grid_set_column_spacing(GTK_GRID(grid), 6);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
    gtk_grid_set_column_homogeneous(GTK_GRID(grid), true);
    int i = 0;
    for (auto name : wallpaper_names()) {
        auto *preview = gtk_drawing_area_new();
        gtk_widget_set_size_request(preview, 60, 42);
        g_object_set_data_full(G_OBJECT(preview), "scene", g_strdup(name.c_str()), g_free);
        gtk_drawing_area_set_draw_func(
            GTK_DRAWING_AREA(preview),
            [](GtkDrawingArea *area, cairo_t *c, int w, int h, gpointer) {
                auto *theme = static_cast<const char *>(g_object_get_data(G_OBJECT(area), "scene"));
                cairo_scale(c, w / 480., h / 320.);
                draw_wallpaper(c, theme, 480, 320, 1.2);
            },
            nullptr, nullptr);
        auto *item = styled(button(
                                "",
                                [this, name] {
                                    cfg.welcome_theme = name;
                                    cfg.workspace_wallpaper = true;
                                    preview_wallpaper({});
                                    save();
                                },
                                wallpaper_title(name).c_str()),
                            "flat");
        auto *hover = gtk_event_controller_motion_new();
        g_signal_connect_data(
            hover, "enter", G_CALLBACK(+[](GtkEventControllerMotion *, double, double, gpointer p) {
                (*static_cast<Action *>(p))();
            }),
            new Action([this, name] { preview_wallpaper(name); }),
            [](gpointer p, GClosure *) { delete static_cast<Action *>(p); }, G_CONNECT_DEFAULT);
        g_signal_connect(hover, "leave", G_CALLBACK(+[](GtkEventControllerMotion *, Window *window) {
                             window->preview_wallpaper({});
                         }),
                         this);
        gtk_widget_add_controller(item, hover);
        gtk_button_set_child(GTK_BUTTON(item), preview);
        gtk_grid_attach(GTK_GRID(grid), item, i % 6, i / 6, 1, 1);
        ++i;
    }
    auto *again = add(welcome, gtk_check_button_new_with_label("Show on startup"));
    gtk_check_button_set_active(GTK_CHECK_BUTTON(again), true);
    connect(again, "toggled", [this, again] {
        cfg.show_welcome_on_startup = gtk_check_button_get_active(GTK_CHECK_BUTTON(again));
        save();
    });
}
} // namespace temper
