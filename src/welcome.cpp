#include "wallpaper.hpp"
#include "window.hpp"

namespace temper {
using namespace ui;
void Window::show_welcome() {
    if (welcome || launch.safe)
        return;
    gtk_widget_set_opacity(stack, .08);
    welcome = styled(column(14), "welcome");
    gtk_widget_set_valign(welcome, GTK_ALIGN_CENTER);
    gtk_widget_set_halign(welcome, GTK_ALIGN_CENTER);
    gtk_overlay_add_overlay(GTK_OVERLAY(workspace), welcome);
    auto dismiss = [this] {
        if (!welcome)
            return;
        gtk_overlay_remove_overlay(GTK_OVERLAY(workspace), welcome);
        welcome = nullptr;
        gtk_widget_set_opacity(stack, 1.0);
        gtk_widget_grab_focus(active()->term->widget());
        gtk_widget_queue_draw(wall);
    };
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
    auto *scene = add(line, label(wallpaper_title(cfg.welcome_theme), "accent"));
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
                                [this, name, scene] {
                                    cfg.welcome_theme = name;
                                    cfg.workspace_wallpaper = true;
                                    gtk_label_set_text(GTK_LABEL(scene), wallpaper_title(name).c_str());
                                    save();
                                },
                                wallpaper_title(name).c_str()),
                            "flat");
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
