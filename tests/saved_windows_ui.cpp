#include "saved_windows_ui.hpp"
#include <atomic>
#include <cassert>
#include <memory>
#include <stdexcept>

using namespace temper;
namespace {
GtkWidget *find(GtkWidget *root, GType type, const char *name = nullptr) {
    if (g_type_is_a(G_OBJECT_TYPE(root), type)) {
        if (!name)
            return root;
        auto *text =
            GTK_IS_LABEL(root) ? gtk_label_get_text(GTK_LABEL(root)) : gtk_button_get_label(GTK_BUTTON(root));
        if (g_strcmp0(text, name) == 0)
            return root;
    }
    for (auto *c = gtk_widget_get_first_child(root); c; c = gtk_widget_get_next_sibling(c))
        if (auto *match = find(c, type, name))
            return match;
    return nullptr;
}

void wait(std::function<bool()> done) {
    auto deadline = g_get_monotonic_time() + 5 * G_TIME_SPAN_SECOND;
    while (!done()) {
        assert(g_get_monotonic_time() < deadline);
        g_main_context_iteration(nullptr, false);
        g_usleep(1000);
    }
}

void click(GtkWidget *w) {
    assert(w && GTK_IS_BUTTON(w));
    g_signal_emit_by_name(w, "clicked");
}

using enum SavedSplit;
const SavedWindow first{
    4, "opaque-v1", "2026-01-03 10:40", {{true, {Pane}}, {false, {Columns, Pane, Rows, Pane, Pane}}}};
const SavedWindow second{5, "opaque-v2", "2026-01-04 11:00", {{false, {Pane}}}};

void restore(GtkWindow *parent) {
    std::vector<SavedWindow> files{first, second};
    unsigned calls = 0;
    GtkWidget *open{};
    auto *main = g_thread_self();
    auto *dialog = saved_windows_dialog(
        parent,
        [&] {
            assert(g_thread_self() != main);
            return files;
        },
        [&](const SavedWindow &window, unsigned tab) -> std::string {
            assert(g_thread_self() == main && window.id == 4 && tab == 2);
            assert(window.pages.size() == 2 && window.pages[0].active);
            ++calls;
            click(open); // No duplicate restore while starting.
            if (calls == 1) {
                assert(window.revision == "opaque-v1");
                return "Saved window changed. Refresh and inspect again.";
            }
            assert(window.revision == "replacement");
            return {};
        },
        [] { assert(false); });
    auto *view = GTK_WIDGET(dialog);
    auto *refresh = find(view, GTK_TYPE_BUTTON, "Refresh");
    auto *inspect = find(view, GTK_TYPE_BUTTON, "Inspect");
    open = find(view, GTK_TYPE_BUTTON, "Open in New Window");
    auto *chooser = GTK_DROP_DOWN(find(view, GTK_TYPE_DROP_DOWN));
    auto *tab = GTK_DROP_DOWN(gtk_widget_get_next_sibling(find(view, GTK_TYPE_LABEL, "Start on")));
    auto ready = [&] { return gtk_widget_is_sensitive(refresh); };
    auto enabled = [&] { return gtk_widget_is_sensitive(open); };
    wait(ready);
    assert(gtk_widget_is_sensitive(inspect) && !enabled());
    click(open);
    assert(!calls);
    auto *item = find(view, GTK_TYPE_LABEL, "2 tabs   ·   4 panes");
    assert(item);
    click(gtk_widget_get_ancestor(item, GTK_TYPE_BUTTON));
    wait(ready);
    assert(enabled() && !find(view, GTK_TYPE_LABEL, "opaque-v1"));
    assert(gtk_drop_down_get_selected(tab) == 0);
    assert(gtk_widget_is_visible(GTK_WIDGET(tab)));
    auto *shape = find(view, GTK_TYPE_LABEL, "columns(pane, rows(pane, pane))");
    assert(shape);
    auto *row = gtk_widget_get_ancestor(shape, GTK_TYPE_BUTTON);
    assert(row && find(row, GTK_TYPE_DRAWING_AREA));
    g_autoptr(GtkWidget) stale = GTK_WIDGET(g_object_ref(row));
    click(row);
    assert(gtk_drop_down_get_selected(tab) == 2 && gtk_widget_has_css_class(row, "selected"));

    // Reorder the inventory. Keep the ID but drop the inspection and old card actions.
    std::swap(files[0], files[1]);
    click(refresh);
    wait(ready);
    assert(!enabled() && gtk_drop_down_get_selected(chooser) == 1);
    click(inspect);
    wait(ready);
    click(stale);
    assert(enabled() && gtk_drop_down_get_selected(tab) == 0);
    gtk_drop_down_set_selected(chooser, 0);
    assert(!enabled() && !gtk_widget_is_visible(GTK_WIDGET(tab)));
    click(open);
    assert(!calls);
    gtk_drop_down_set_selected(chooser, 1);
    click(inspect);
    wait(ready);
    gtk_drop_down_set_selected(tab, 2);
    files[1].revision = "replacement";
    click(open);
    assert(!enabled() && calls == 1 && gtk_widget_is_visible(view));
    assert(find(view, GTK_TYPE_LABEL, "Saved window changed. Refresh and inspect again."));
    click(inspect);
    wait(ready);
    assert(!enabled() &&
           find(view, GTK_TYPE_LABEL, "This window changed or is in use. Refresh and inspect it again."));
    click(refresh);
    wait(ready);
    click(inspect);
    wait(ready);
    gtk_drop_down_set_selected(tab, 2);
    g_autoptr(GtkWidget) retained = GTK_WIDGET(g_object_ref(open));
    click(open);
    click(retained);
    assert(calls == 2 && gtk_widget_is_visible(GTK_WIDGET(parent)));
}

void unavailable(GtkWindow *parent) {
    int attempt = 0;
    bool restored = false;
    auto *dialog = saved_windows_dialog(
        parent,
        [&]() -> std::vector<SavedWindow> {
            if (++attempt == 1)
                throw std::runtime_error("private path");
            if (attempt == 2)
                return {};
            if (attempt <= 4)
                return {{7, "broken", "", {{true, {Rows, Pane}}}}};
            return {second};
        },
        [&](const SavedWindow &window, unsigned tab) -> std::string {
            assert(window.id == 5 && tab == 0);
            restored = true;
            return {};
        },
        [] { assert(false); });
    auto *view = GTK_WIDGET(dialog);
    auto *refresh = find(view, GTK_TYPE_BUTTON, "Refresh");
    auto *inspect = find(view, GTK_TYPE_BUTTON, "Inspect");
    auto *open = find(view, GTK_TYPE_BUTTON, "Open in New Window");
    auto ready = [&] { return gtk_widget_is_sensitive(refresh); };
    wait(ready);
    assert(find(view, GTK_TYPE_LABEL, "Could not read saved windows. Try refreshing the list."));
    assert(!find(view, GTK_TYPE_LABEL, "private path"));
    click(refresh);
    wait(ready);
    assert(!gtk_widget_is_sensitive(inspect) && find(view, GTK_TYPE_LABEL, "No saved windows available."));
    click(refresh);
    wait(ready);
    click(inspect);
    wait(ready);
    assert(!gtk_widget_is_sensitive(open) && !restored);
    click(refresh);
    wait(ready);
    click(inspect);
    wait(ready);
    assert(gtk_widget_is_sensitive(open) && !gtk_widget_is_visible(find(view, GTK_TYPE_LABEL, "Start on")));
    click(open);
    assert(restored);
}

void import_and_close(GtkWindow *parent) {
    bool imported = false;
    auto *dialog =
        saved_windows_dialog(parent, [] { return std::vector<SavedWindow>{}; }, {}, [&] { imported = true; });
    auto *button = find(GTK_WIDGET(dialog), GTK_TYPE_BUTTON, "Import an Anvil or Forge layout");
    wait([&] { return gtk_widget_is_sensitive(button); });
    click(button);
    assert(imported);
    auto done = std::make_shared<std::atomic_bool>(false);
    dialog = saved_windows_dialog(
        parent,
        [done] {
            *done = true;
            return std::vector<SavedWindow>{first};
        },
        [](const SavedWindow &, unsigned) -> std::string {
            assert(false);
            return {};
        },
        {});
    gtk_window_destroy(parent);
    wait([&] { return done->load(); });
    while (g_main_context_iteration(nullptr, false)) {
    }
}
} // namespace

int main() {
    if (!gtk_init_check())
        return 0;
    auto *parent = GTK_WINDOW(gtk_window_new());
    gtk_window_present(parent);
    restore(parent);
    unavailable(parent);
    import_and_close(parent);
}
