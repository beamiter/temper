#include "blocks.hpp"
#include "ui.hpp"
#include <cassert>
#include <cmath>

using namespace temper;
using namespace temper::ui;

static void wait_for(auto check) {
    const auto end = g_get_monotonic_time() + 3 * G_USEC_PER_SEC;
    while (!check() && g_get_monotonic_time() < end) {
        g_main_context_iteration(nullptr, false);
        g_usleep(2000);
    }
    assert(check());
}

int main() {
    if (!gtk_init_check())
        return 0;
    auto *window = GTK_WINDOW(gtk_window_new());
    gtk_window_set_default_size(window, 480, 240);
    auto *list = pad(column(8), 10);
    auto *feed = scroll(list);
    gtk_window_set_child(window, feed);
    auto *a = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(feed));
    GtkWidget *selected{}, *hidden{};
    for (int i = 0; i < 24; ++i) {
        auto *card = add(list, styled(column(4), "card"));
        add(add(card, row(4)), label("Command"));
        auto *output = add(card, label("First line\nSecond line"));
        if (i == 9) {
            selected = styled(card, "selected");
            hidden = output;
            visible(output, false);
        }
    }
    gtk_window_present(window);
    wait_for([&] { return gtk_adjustment_get_upper(a) > 600; });
    auto position = [&] {
        graphene_rect_t bounds;
        assert(gtk_widget_compute_bounds(selected, feed, &bounds));
        return bounds.origin.y;
    };
    gtk_adjustment_set_value(a, position() + 3);
    wait_for([&] { return std::abs(position() + 3) <= 1; });
    const double total = gtk_adjustment_get_upper(a);
    apply_block_density(list, true);
    apply_block_density(list, true);
    wait_for([&] { return gtk_adjustment_get_upper(a) < total - 50 && std::abs(position() + 3) <= 1; });
    assert(gtk_widget_has_css_class(list, "block-compact"));
    assert(gtk_box_get_spacing(GTK_BOX(list)) < 8 && gtk_box_get_spacing(GTK_BOX(selected)) < 4);
    assert(gtk_widget_has_css_class(selected, "selected") && !gtk_widget_get_visible(hidden));

    gtk_adjustment_set_value(a, gtk_adjustment_get_upper(a));
    apply_block_density(list, false);
    wait_for([&] {
        return gtk_adjustment_get_upper(a) == total &&
               std::abs(gtk_adjustment_get_value(a) + gtk_adjustment_get_page_size(a) - total) <= 1;
    });
    assert(!gtk_widget_has_css_class(list, "block-compact"));
    assert(gtk_box_get_spacing(GTK_BOX(list)) == 8 && gtk_widget_get_margin_top(list) == 10);
    assert(gtk_box_get_spacing(GTK_BOX(selected)) == 4);
    assert(gtk_box_get_spacing(GTK_BOX(gtk_widget_get_first_child(selected))) == 4);
    assert(gtk_widget_has_css_class(selected, "selected") && !gtk_widget_get_visible(hidden));
    apply_block_density(list, true);
    gtk_window_destroy(window);
}
