#include "file_access.hpp"
#include "files.hpp"
#include <cassert>
#include <fstream>

namespace {
using namespace std;
using namespace temper;
namespace fs = std::filesystem;

GtkWidget *find(GtkWidget *w, GType type, const char *name = nullptr) {
    if (g_type_is_a(G_OBJECT_TYPE(w), type)) {
        if (!name || (GTK_IS_BUTTON(w) && !g_strcmp0(gtk_button_get_label(GTK_BUTTON(w)), name)) ||
            (GTK_IS_LABEL(w) && g_str_has_prefix(gtk_label_get_text(GTK_LABEL(w)), name)))
            return w;
    }
    for (auto *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c))
        if (auto *match = find(c, type, name))
            return match;
    return nullptr;
}

GtkWidget *preview(GtkWindow *parent) {
    auto *windows = gtk_window_get_toplevels();
    for (guint i = 0; i < g_list_model_get_n_items(windows); ++i) {
        g_autoptr(GtkWindow) w = GTK_WINDOW(g_list_model_get_item(windows, i));
        if (gtk_window_get_transient_for(w) == parent &&
            !g_strcmp0(gtk_window_get_title(w), "Local source preview"))
            return GTK_WIDGET(w);
    }
    return nullptr;
}

string text(GtkTextBuffer *buffer, bool selection = false) {
    GtkTextIter a, b;
    if (selection) {
        if (!gtk_text_buffer_get_selection_bounds(buffer, &a, &b))
            return {};
    } else
        gtk_text_buffer_get_bounds(buffer, &a, &b);
    g_autofree char *raw = gtk_text_buffer_get_text(buffer, &a, &b, true);
    return raw;
}

void wait_ready(GtkWidget *window, GtkWidget *read, const char *action = "Reload") {
    auto end = g_get_monotonic_time() + 8 * G_USEC_PER_SEC;
    while (!gtk_widget_get_sensitive(read) && g_get_monotonic_time() < end) {
        g_main_context_iteration(nullptr, false);
        g_usleep(1000);
    }
    assert(gtk_widget_get_sensitive(read) && read == find(window, GTK_TYPE_BUTTON, action));
}

void literal_location(GtkWindow *parent, const string &path) {
    const string exact = path + ":02";
    ofstream(path) << "first\nsecond\nthird";
    auto open = [&] {
        preview_file(parent, path, 2, 0, ":02");
        auto *win = preview(parent);
        auto *read = find(win, GTK_TYPE_BUTTON, "Read local file");
        auto *buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(find(win, GTK_TYPE_TEXT_VIEW)));
        assert(read && text(buf).empty() && find(win, GTK_TYPE_LABEL, exact.c_str()));
        assert(find(win, GTK_TYPE_LABEL, "Read the exact filename"));
        return tuple{win, read, buf};
    };
    {
        auto [win, read, buf] = open();
        // The literal name appears after confirmation was shown.
        ofstream(exact) << "literal file";
        g_signal_emit_by_name(read, "clicked");
        wait_ready(win, read);
        assert(text(buf, true) == "literal file");
        fs::remove(exact);
        g_signal_emit_by_name(read, "clicked");
        wait_ready(win, read);
        assert(text(buf) == "literal file");
        gtk_window_destroy(GTK_WINDOW(win));
    }
    {
        auto [win, read, buf] = open();
        g_signal_emit_by_name(read, "clicked");
        wait_ready(win, read);
        assert(text(buf, true) == "second");
        // A later literal file must not redirect a reload of the fallback.
        ofstream(exact) << "literal file";
        g_signal_emit_by_name(read, "clicked");
        wait_ready(win, read);
        assert(text(buf, true) == "second");
        gtk_window_destroy(GTK_WINDOW(win));
        fs::remove(exact);
    }
    for (bool symlink : {true, false}) {
        if (symlink)
            fs::create_symlink(path, exact);
        else
            fs::create_directory(exact);
        auto [win, read, buf] = open();
        g_signal_emit_by_name(read, "clicked");
        wait_ready(win, read, "Retry");
        assert(text(buf).empty());
        gtk_window_destroy(GTK_WINDOW(win));
        fs::remove(exact);
    }
}

bool press(GtkWidget *window, guint key, GdkModifierType modifiers) {
    g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(window);
    for (guint i = 0; i < g_list_model_get_n_items(controllers); ++i) {
        g_autoptr(GtkEventController) item = GTK_EVENT_CONTROLLER(g_list_model_get_item(controllers, i));
        if (!GTK_IS_EVENT_CONTROLLER_KEY(item) ||
            gtk_event_controller_get_propagation_phase(item) != GTK_PHASE_CAPTURE)
            continue;
        gboolean handled = false;
        g_signal_emit_by_name(item, "key-pressed", key, 0, modifiers, &handled);
        if (handled)
            return true;
    }
    return false;
}

void pending_jump(GtkWindow *parent, const string &path) {
    {
        ofstream out(path);
        for (int i = 1; i <= 901; ++i)
            out << i << " ferry\n";
    }
    preview_file(parent, path);
    auto *window = preview(parent);
    auto *read = find(window, GTK_TYPE_BUTTON, "Read local file");
    assert(!press(window, GDK_KEY_j, GDK_CONTROL_MASK));
    g_signal_emit_by_name(read, "clicked");
    auto *next = find(window, GTK_TYPE_BUTTON, "Next page");
    auto *entry = gtk_widget_get_prev_sibling(gtk_widget_get_prev_sibling(next));
    auto *view = find(window, GTK_TYPE_TEXT_VIEW);
    auto *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
    auto *number = GTK_EDITABLE(entry);
    auto current = [&] { return string(gtk_editable_get_text(number)); };
    // The worker may have read the file, but it has not yet dispatched
    // its result. Enter a complete destination while the total is unknown.
    assert(press(window, GDK_KEY_j, GDK_CONTROL_MASK));
    assert(find(window, GTK_TYPE_LABEL, "/ …"));
    gtk_editable_set_text(number, "3");
    g_signal_emit_by_name(entry, "activate");
    wait_ready(window, read);
    assert(current() == "3" && text(buffer).starts_with("601 ferry"));
    assert(!press(window, GDK_KEY_Home, GdkModifierType(GDK_ALT_MASK | GDK_SHIFT_MASK)));
    assert(!press(window, GDK_KEY_j, GdkModifierType(GDK_CONTROL_MASK | GDK_ALT_MASK)));
    for (auto [key, expected] :
         {pair{GDK_KEY_KP_Home, "1"}, pair{GDK_KEY_KP_Page_Down, "2"}, pair{GDK_KEY_KP_End, "4"},
          pair{GDK_KEY_KP_Page_Up, "3"}, pair{GDK_KEY_Home, "1"}}) {
        assert(press(window, key, GDK_ALT_MASK));
        wait_ready(window, read);
        assert(current() == expected);
    }
    // Submit the next draft before letting the GTK thread process the
    // completion of page two. No timer or large fixture is needed.
    g_signal_emit_by_name(next, "clicked");
    assert(!gtk_widget_get_sensitive(read));
    assert(gtk_widget_grab_focus(entry));
    gtk_editable_set_text(number, "4");
    wait_ready(window, read);
    assert(text(buffer).starts_with("301 ferry") && current() == "4");
    assert(gtk_widget_is_ancestor(gtk_window_get_focus(GTK_WINDOW(window)), entry));
    g_signal_emit_by_name(entry, "activate");
    wait_ready(window, read);
    assert(text(buffer).starts_with("901 ferry") && current() == "4");
    for (const char *draft : {"3", "9"}) {
        assert(gtk_widget_grab_focus(entry));
        gtk_editable_set_text(number, draft);
        if (*draft == '9')
            g_signal_emit_by_name(entry, "activate");
        assert(gtk_widget_grab_focus(view));
        assert(current() == "4" && text(buffer).starts_with("901 ferry"));
    }
    gtk_window_destroy(GTK_WINDOW(window));
    // Editing the draft after Enter or leaving the field cancels submission.
    for (bool leave : {false, true}) {
        preview_file(parent, path);
        window = preview(parent);
        read = find(window, GTK_TYPE_BUTTON, "Read local file");
        g_signal_emit_by_name(read, "clicked");
        assert(press(window, GDK_KEY_j, GDK_CONTROL_MASK));
        next = find(window, GTK_TYPE_BUTTON, "Next page");
        entry = gtk_widget_get_prev_sibling(gtk_widget_get_prev_sibling(next));
        number = GTK_EDITABLE(entry);
        gtk_editable_set_text(number, "4");
        g_signal_emit_by_name(entry, "activate");
        if (leave)
            gtk_widget_grab_focus(find(window, GTK_TYPE_BUTTON, "Copy path"));
        else
            gtk_editable_set_text(number, "2");
        wait_ready(window, read);
        buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(find(window, GTK_TYPE_TEXT_VIEW)));
        assert(text(buffer).starts_with("1 ferry") && current() == (leave ? "1" : "2"));
        gtk_window_destroy(GTK_WINDOW(window));
    }
}

void check(GtkWindow *parent, shared_ptr<const local::ProjectRoot> root, const string &path, int line,
           const string &body, const string &selected, bool converted) {
    if (root)
        preview_reference(parent, path, line, line ? 2 : 0, 0, root);
    else if (line)
        preview_file(parent, path, line);
    else
        preview_file(parent, path);
    auto *window = preview(parent);
    assert(window);
    auto *read = find(window, GTK_TYPE_BUTTON, "Read local file");
    auto *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(find(window, GTK_TYPE_TEXT_VIEW)));
    assert(read && text(buffer).empty());
    if (converted && line)
        assert(find(window, GTK_TYPE_LABEL, "Source locations do not map"));
    auto load = [&] {
        g_signal_emit_by_name(read, "clicked");
        wait_ready(window, read);
    };
    load();
    assert(text(buffer) == body && text(buffer, true) == selected);
    auto *location = find(window, GTK_TYPE_BUTTON, "Copy location");
    assert(bool(location && gtk_widget_get_visible(location)) == !converted);
    assert(bool(find(window, GTK_TYPE_MENU_BUTTON)) == (!converted && !root));
    if (converted && line) {
        // A changed notebook must not apply the reported raw position on
        // reload. A broken rewrite must retain only the last safe rendering.
        ofstream(path) << R"({"cells":[{"cell_type":"code","source":"new","outputs":["private"]}]})";
        load();
        assert(text(buffer) == "[code]\nnew" && text(buffer, true).empty());
        ofstream(path) << R"({"cells":[{"cell_type":"code","outputs":["private"]}]})";
        load();
        assert(text(buffer) == "[code]\nnew");
    }
    gtk_window_destroy(GTK_WINDOW(window));
}
} // namespace

int main() {
    if (!gtk_init_check())
        return 0;
    g_object_set(gtk_settings_get_default(), "gtk-enable-animations", false, nullptr);
    g_autofree char *dir = g_dir_make_tmp("temper-document-reference-XXXXXX", nullptr);
    assert(dir);
    auto project = fs::canonical(dir);
    auto root = local::ProjectRoot::open(project);
    assert(root);
    auto *parent = GTK_WINDOW(gtk_window_new());
    gtk_window_present(parent);
    auto csv = project / "data.Csv", log = project / "data.log", notebook = project / "test.Ipynb";
    ofstream(csv) << "A,B\n1,2";
    string rows;
    for (int i = 0; i < 300; ++i)
        rows += "ok\n";
    ofstream(log) << rows << "tail";
    for (bool anchored : {false, true}) {
        auto anchor = anchored ? root : nullptr;
        check(parent, anchor, csv, 0, "A │ B\n──┼──\n1 │ 2", "A │ B", true);
        check(parent, anchor, csv, 2, "A,B\n1,2", anchored ? "," : "1,2", false);
        check(parent, anchor, log, 0, rows, "ok", true);
        check(parent, anchor, log, 301, rows + "tail", anchored ? "a" : "tail", false);
        ofstream(notebook) << R"({"cells":[{"cell_type":"code","source":["中文"],"outputs":["private"]}]})";
        for (int line : {0, 2})
            check(parent, anchor, notebook, line, "[code]\n中文", "[code]", true);
    }
    pending_jump(parent, log);
    literal_location(parent, log);
    gtk_window_destroy(parent);
    fs::remove_all(dir);
}
