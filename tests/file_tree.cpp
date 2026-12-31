#include "files.hpp"
#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <stdexcept>

namespace {
using namespace std;
namespace fs = std::filesystem;

template <class Predicate> void wait_for(Predicate ready, const string &what) {
    auto end = g_get_monotonic_time() + 5000000;
    while (!ready()) {
        if (g_get_monotonic_time() >= end)
            throw runtime_error("File tree timed out waiting for " + what);
        g_main_context_iteration(nullptr, false);
        g_usleep(1000);
    }
}

GtkWidget *lookup(GtkWidget *w, const string &name, bool button = false) {
    auto matches = [&](const char *s) { return s && s == name; };
    if ((!button || GTK_IS_BUTTON(w)) &&
        (matches(gtk_widget_get_name(w)) || matches(gtk_widget_get_tooltip_text(w)) ||
         (GTK_IS_BUTTON(w) && matches(gtk_button_get_label(GTK_BUTTON(w)))) ||
         (GTK_IS_CHECK_BUTTON(w) && matches(gtk_check_button_get_label(GTK_CHECK_BUTTON(w)))) ||
         (GTK_IS_LABEL(w) && matches(gtk_label_get_text(GTK_LABEL(w))))))
        return w;
    for (auto *child = gtk_widget_get_first_child(w); child; child = gtk_widget_get_next_sibling(child)) {
        // Closed popovers still have menu items. Only query them via their menu button.
        if (!GTK_IS_POPOVER(child))
            if (auto *hit = lookup(child, name, button))
                return hit;
    }
    return nullptr;
}
GtkWidget *get(GtkWidget *root, const string &name) {
    auto *w = lookup(root, name);
    if (!w)
        throw runtime_error("Missing control: " + name);
    return w;
}
void click(GtkWidget *root, const string &name) {
    auto *button = lookup(root, name, true);
    if (!button || !gtk_widget_is_sensitive(button))
        throw runtime_error("Unavailable button: " + name);
    g_signal_emit_by_name(button, "clicked");
}
string contents(const fs::path &file) {
    ifstream input(file);
    string text;
    assert(input);
    getline(input, text);
    return text;
}
GtkWidget *window(const string &title) {
    GtkWidget *result = nullptr;
    wait_for(
        [&] {
            auto *windows = gtk_window_get_toplevels();
            for (guint i = 0; i < g_list_model_get_n_items(windows); ++i) {
                g_autoptr(GtkWindow) w = GTK_WINDOW(g_list_model_get_item(windows, i));
                if (!g_strcmp0(gtk_window_get_title(w), title.c_str()) &&
                    gtk_widget_get_mapped(GTK_WIDGET(w))) {
                    result = GTK_WIDGET(w);
                    return true;
                }
            }
            return false;
        },
        title);
    return result;
}

struct Tree {
    GtkWindow *owner = GTK_WINDOW(gtk_window_new());
    GtkWidget *panel, *location, *filter, *status, *root_menu;
    fs::path cwd, opened;
    explicit Tree(const fs::path &base, bool writable = true, function<temper::FilePathInsert()> capture = {})
        : cwd(base) {
        panel = temper::files_panel(
            base, [this](string dir) { opened = dir; }, {}, [this] { return cwd.string(); }, writable, {},
            std::move(capture));
        gtk_window_set_default_size(owner, 500, 540);
        gtk_window_set_child(owner, panel);
        location = get(panel, "file-location");
        filter = get(panel, "file-filter");
        status = get(panel, "file-status");
        root_menu = get(panel, "Folder actions");
        gtk_window_present(owner);
        ready(base);
    }
    ~Tree() { gtk_window_destroy(owner); }
    void ready(const fs::path &dir) {
        wait_for(
            [&] {
                return gtk_widget_get_mapped(panel) && gtk_widget_get_width(root_menu) > 0 &&
                       gtk_widget_is_sensitive(root_menu) &&
                       dir.string() == gtk_editable_get_text(GTK_EDITABLE(location));
            },
            dir);
    }
    void enter(const string &path, const fs::path &expected) {
        gtk_editable_set_text(GTK_EDITABLE(location), path.c_str());
        g_signal_emit_by_name(location, "activate");
        ready(expected);
    }
    void visible(const fs::path &path) {
        wait_for(
            [&] {
                auto *item = lookup(panel, path);
                return item && gtk_widget_get_width(item) && gtk_widget_is_sensitive(item);
            },
            path);
    }
    GtkWidget *menu(const fs::path &path = {}) {
        auto *item = root_menu;
        if (!path.empty()) {
            visible(path);
            item = get(gtk_widget_get_parent(get(panel, path)), "File actions");
        }
        assert(GTK_IS_MENU_BUTTON(item) && gtk_widget_is_sensitive(item));
        gtk_widget_grab_focus(item);
        gtk_menu_button_popup(GTK_MENU_BUTTON(item));
        auto *popup = gtk_menu_button_get_popover(GTK_MENU_BUTTON(item));
        auto *content = gtk_popover_get_child(popup);
        assert(content);
        return content;
    }
    void check_status(const string &expected) { assert(expected == gtk_label_get_text(GTK_LABEL(status))); }
};

void preview(const fs::path &file) {
    auto *win = window("Local source preview");
    assert(lookup(win, file));
    wait_for([&] { return lookup(win, "Reload") && gtk_widget_get_visible(get(win, "Copy text")); },
             "file preview");
    gtk_window_destroy(GTK_WINDOW(win));
}

void navigation(const fs::path &root) {
    Tree t(root);
    auto dest = root / "dest";
    temper::follow_files(t.panel, dest);
    temper::follow_files(t.panel, root);
    t.ready(root);
    temper::follow_files(t.panel, dest);
    temper::follow_files(t.panel, {});
    t.ready(root);
    gtk_editable_set_text(GTK_EDITABLE(t.location), "dest");
    g_signal_emit_by_name(t.location, "activate");
    gtk_editable_set_text(GTK_EDITABLE(t.location), "other draft");
    t.visible(dest / "existing");
    assert(string(gtk_editable_get_text(GTK_EDITABLE(t.location))) == "other draft");
    click(t.panel, "Back · Alt+Left");
    t.ready(root);
    assert(!lookup(t.panel, root / "alias") && !lookup(t.panel, root / ".hidden"));
    gtk_check_button_set_active(GTK_CHECK_BUTTON(get(t.panel, "Hidden")), true);
    assert(lookup(t.panel, root / ".hidden"));
    t.enter("dest", dest);
    t.enter("does-not-exist", dest);
    assert(gtk_widget_has_css_class(t.status, "bad") && lookup(t.panel, dest / "existing"));
    click(t.panel, "Back · Alt+Left");
    t.ready(root);
    assert(!gtk_widget_is_sensitive(get(t.panel, "Back · Alt+Left")));
    click(t.panel, "Forward · Alt+Right");
    t.ready(dest);
    click(t.panel, "Up · Alt+Up");
    t.ready(root);
    t.enter("alpha.txt", root);
    preview(root / "alpha.txt");
    click(t.menu(dest), "Open terminal here");
    wait_for([&] { return t.opened == dest; }, "new shell");
    click(t.menu(dest), "Open folder");
    t.ready(dest);
    temper::follow_files(t.panel, root);
    t.ready(dest); // Refocusing the same shell must preserve a manual location.
    temper::follow_files(t.panel, root / "other");
    t.ready(root / "other");
    click(t.panel, "Current terminal directory");
    t.ready(root);
    click(t.panel, "Home · Alt+Home");
    t.ready(root.parent_path());
    t.enter("~/tree", root);
    click(t.panel, "Back · Alt+Left");
    t.ready(root.parent_path());
    t.enter("tree/other", root / "other");
    assert(!gtk_widget_is_sensitive(get(t.panel, "Forward · Alt+Right")));
}

void changed_directory(const fs::path &root) {
    auto old = root / "target";
    fs::create_directory(old);
    Tree t(root);
    t.visible(old);
    fs::rename(old, root / "was");
    fs::create_directory_symlink(root / "dest", old);
    click(t.menu(old), "Open terminal here");
    wait_for([&] { return gtk_widget_has_css_class(t.status, "bad"); }, "folder replacement");
    assert(t.opened.empty());
}

void edits(const fs::path &root) {
    Tree t(root);
    auto folder = root / "新 folder", file = folder / "note.txt";
    click(t.menu(), "New folder…");
    auto *prompt = window("New folder");
    auto *name = GTK_EDITABLE(get(prompt, "file-name"));
    gtk_editable_set_text(name, "dest/invalid");
    click(prompt, "New folder");
    assert(!fs::exists(root / "dest/invalid") && gtk_widget_get_mapped(prompt));
    gtk_editable_set_text(name, folder.filename().c_str());
    click(prompt, "New folder");
    t.ready(root);
    assert(fs::is_directory(folder));
    click(t.menu(folder), "New file…");
    name = GTK_EDITABLE(get(window("New file"), "file-name"));
    gtk_editable_set_text(name, "note.txt");
    g_signal_emit_by_name(name, "activate");
    t.ready(root);
    t.visible(file);
    assert(fs::is_empty(file));

    ofstream(file) << "original";
    ofstream(folder / "taken") << "existing";
    auto rename_to = [&](const char *new_name) {
        click(t.menu(file), "Rename…");
        auto *rename = window("Rename");
        auto *field = GTK_EDITABLE(get(rename, "file-name"));
        assert(string(gtk_editable_get_text(field)) == "note.txt");
        gtk_editable_set_text(field, new_name);
        click(rename, "Rename");
    };
    rename_to("taken");
    click(window("File operation stopped"), "Close");
    t.ready(root);
    assert(contents(file) == "original" && contents(folder / "taken") == "existing");
    rename_to("renamed");
    t.ready(root);
    t.visible(folder / "renamed");
    assert(!fs::exists(file) && contents(folder / "renamed") == "original");
    click(t.menu(folder / "renamed"), "Move to Trash…");
    click(window("Move to Trash"), "Cancel");
    assert(contents(folder / "renamed") == "original");
    click(t.menu(), "New file…");
    auto *stale = window("New file");
    gtk_editable_set_text(GTK_EDITABLE(get(stale, "file-name")), "stale");
    temper::follow_files(t.panel, root / "other");
    t.ready(root / "other");
    click(stale, "New file");
    assert(lookup(stale, "Folder changed. Close this dialog and try again."));
    click(stale, "Cancel");
    assert(!fs::exists(root / "stale") && !fs::exists(root / "other/stale"));
}

void clipboard(const fs::path &root) {
    Tree t(root);
    auto a = root / "alpha.txt", b = root / "beta.log", dest = root / "dest";
    click(t.panel, "Select");
    click(t.panel, a);
    click(t.panel, b);
    t.check_status("2 selected");
    gtk_editable_set_text(GTK_EDITABLE(t.filter), "path:ALPHA");
    assert(!lookup(t.panel, b));
    t.check_status("1 selected");
    gtk_editable_set_text(GTK_EDITABLE(t.filter), "");
    t.check_status("1 selected");
    click(t.panel, b);
    click(t.menu(), "Copy 2 items");
    click(t.menu(dest), "Paste here…");
    auto *copy = window("Copy here");
    assert(lookup(copy, a) && lookup(copy, b) && lookup(copy, dest));
    assert(!fs::exists(dest / "alpha.txt"));
    click(copy, "Copy here");
    t.ready(root);
    t.visible(dest / "beta.log");
    assert(fs::exists(a) && fs::exists(b) && contents(dest / "alpha.txt") == "alpha" &&
           contents(dest / "beta.log") == "beta");
    click(t.menu(a), "Cut");
    t.enter("other", root / "other");
    click(t.panel, "Paste in current folder");
    click(window("Move here"), "Move here");
    t.ready(root / "other");
    assert(!fs::exists(a) && fs::exists(root / "other/alpha.txt"));
    assert(!gtk_widget_get_visible(get(t.panel, "Paste in current folder")));

    // A clipboard entry cannot be silently redirected to a replacement at the same path.
    t.enter("..", root);
    click(t.menu(b), "Copy");
    fs::rename(b, root / "old");
    ofstream(b) << "replacement";
    click(t.menu(root / "other"), "Paste here…");
    click(window("Copy here"), "Copy here");
    click(window("File operation stopped"), "Close");
    t.ready(root);
    assert(!fs::exists(root / "other/beta.log"));
}

string read_clipboard(GtkWidget *widget) {
    optional<string> text;
    gdk_clipboard_read_text_async(
        gtk_widget_get_clipboard(widget), nullptr,
        [](GObject *obj, GAsyncResult *result, gpointer data) {
            g_autofree char *s = gdk_clipboard_read_text_finish(GDK_CLIPBOARD(obj), result, nullptr);
            *static_cast<optional<string> *>(data) = s ? s : "";
        },
        &text);
    wait_for([&] { return text.has_value(); }, "clipboard text");
    return *text;
}

void path_actions(const fs::path &root) {
    const auto folder = root / "paths", child = folder / "a b'文", outside = root / "beta.log";
    fs::create_directory(folder);
    ofstream(child) << "test";
    ofstream(folder / "bad\nname");
    ofstream(folder / "hidden\u202econtrol");
    vector<string> inserted;
    int pane = 1;
    Tree t(root, true, [&]() -> temper::FilePathInsert {
        if (!pane)
            return {};
        return [&, captured = pane](const vector<string> &paths) {
            if (captured != pane)
                return false;
            inserted = paths;
            return true;
        };
    });
    click(t.menu(outside), "Copy");
    click(t.panel, folder);
    t.visible(child);
    assert(!lookup(t.panel, folder / "bad\nname") && !lookup(t.panel, folder / "hidden\u202econtrol"));
    click(t.panel, "Select");
    click(t.panel, child);
    click(t.panel, folder);
    // Text actions preserve nested selections in visible order.
    click(t.menu(child), "Copy 2 paths");
    wait_for([&] { return lookup(t.panel, "2 paths copied"); }, "multi-path copy");
    assert(read_clipboard(t.panel) == folder.string() + "\n" + child.string());
    click(t.menu(), "Insert 2 paths in terminal");
    wait_for([&] { return !inserted.empty(); }, "insert paths");
    assert((inserted == vector<string>{folder, child}));
    inserted.clear();
    click(t.menu(outside), "Copy path");
    wait_for([&] { return lookup(t.panel, "Path copied"); }, "single path");
    assert(read_clipboard(t.panel) == outside);
    auto *menu = t.menu(child);
    ++pane;
    click(menu, "Insert 2 paths in terminal");
    wait_for([&] { return gtk_widget_has_css_class(t.status, "bad"); }, "changed terminal");
    assert(inserted.empty());
    menu = t.menu(folder);
    fs::rename(child, folder / "moved");
    ofstream(child) << "new";
    click(menu, "Copy 2 paths");
    wait_for([&] { return lookup(t.panel, "Item changed or unavailable. Refresh and try again."); },
             "replaced selection");
    assert(read_clipboard(t.panel) == outside);
    pane = 0;
    menu = t.menu(root / "dest");
    assert(!gtk_widget_is_sensitive(get(menu, "Insert path in terminal")));
    click(menu, "Paste here…");
    auto *dialog = window("Copy here");
    assert(lookup(dialog, outside));
    click(dialog, "Cancel");
}

void conflicts(const fs::path &root, bool move) {
    auto source = root / (move ? "move" : "copy");
    auto dest = source / "destination", retry = source / "retry";
    fs::create_directories(dest);
    fs::create_directory(retry);
    for (auto name : {"a", "b", "c"})
        ofstream(source / name) << name;
    ofstream(dest / "b") << "keep";
    Tree t(source);
    click(t.panel, "Select");
    for (auto name : {"a", "b", "c"})
        click(t.panel, source / name);
    click(t.menu(), move ? "Cut 3 items" : "Copy 3 items");
    click(t.menu(dest), "Paste here…");
    auto action = move ? "Move here" : "Copy here";
    auto *confirm = window(action);
    assert(lookup(confirm, "Existing names will be skipped. Other errors stop the batch."));
    click(confirm, action);
    auto *report = window("File operation results");
    assert(lookup(report, "2/3 completed. Skipped 1 existing item."));
    assert(lookup(report, dest / "b"));
    click(report, "Close");
    t.ready(source);
    assert(contents(dest / "a") == "a" && contents(dest / "b") == "keep" && contents(dest / "c") == "c");
    assert(fs::exists(source / "a") != move && fs::exists(source / "c") != move);
    assert(contents(source / "b") == "b");

    // Copy keeps the whole selection. Cut retains just the conflicting item.
    click(t.menu(retry), "Paste here…");
    auto *again = window(action);
    assert(lookup(again, source / "b"));
    assert(bool(lookup(again, source / "a")) != move && bool(lookup(again, source / "c")) != move);
    click(again, action);
    t.ready(source);
    assert(contents(retry / "b") == "b" && fs::exists(source / "b") != move);
    assert(fs::exists(retry / "a") != move && fs::exists(retry / "c") != move);
    assert(bool(gtk_widget_get_visible(get(t.panel, "Paste in current folder"))) != move);
}

void readonly(const fs::path &root) {
    Tree t(root, false);
    assert(!gtk_widget_is_visible(get(t.panel, "Select")));
    auto *menu = t.menu();
    assert(!lookup(menu, "New file…") && !lookup(menu, "Paste here…"));
    click(menu, "Open terminal here");
    wait_for([&] { return t.opened == root; }, "read-only shell");
    auto *row = t.menu(root / "beta.log");
    for (auto name : {"Cut", "Copy", "Rename…", "Move to Trash…", "Insert path in terminal"})
        assert(!lookup(row, name));
    click(row, "Copy path");
    wait_for([&] { return lookup(t.panel, "Path copied"); }, "read-only path");
    assert(read_clipboard(t.panel) == root / "beta.log");
    click(t.menu(root / "beta.log"), "Preview file");
    preview(root / "beta.log");
}
void drop_file(const fs::path &root) {
    Tree t(root);
    auto source = root.parent_path() / "dragged.txt";
    auto dest = root / source.filename();
    ofstream(source) << "example";
    g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(t.panel);
    for (guint i = 0; i < g_list_model_get_n_items(controllers); ++i) {
        g_autoptr(GObject) controller = G_OBJECT(g_list_model_get_item(controllers, i));
        if (!GTK_IS_DROP_TARGET(controller))
            continue;
        assert(gtk_drop_target_get_actions(GTK_DROP_TARGET(controller)) == GDK_ACTION_COPY);
        g_autoptr(GFile) file = g_file_new_for_path(source.c_str());
        for (auto action : {"Cancel", "Copy here"}) {
            GValue value = G_VALUE_INIT;
            g_value_init(&value, GDK_TYPE_FILE_LIST);
            g_value_take_boxed(&value, gdk_file_list_new_from_array(&file, 1));
            gboolean accepted = false;
            g_signal_emit_by_name(controller, "drop", &value, 1., 1., &accepted);
            g_value_unset(&value);
            assert(accepted);
            auto *dialog = window("Copy here");
            assert(!fs::exists(dest));
            click(dialog, action);
            t.ready(root);
        }
        assert(contents(source) == "example" && contents(dest) == "example");
        return;
    }
    throw runtime_error("Missing file drop target");
}
} // namespace

int main() {
    char pattern[] = "/tmp/temper-file-tree-XXXXXX";
    if (!mkdtemp(pattern))
        return 1;
    auto home = fs::canonical(pattern), root = home / "tree";
    fs::create_directories(root / "dest");
    fs::create_directories(root / "other");
    fs::current_path(home);
    g_setenv("HOME", home.c_str(), true);
    g_setenv("XDG_DATA_HOME", (home / "data").c_str(), true);
    g_setenv("XDG_CACHE_HOME", (home / "cache").c_str(), true);
    g_setenv("XDG_CONFIG_HOME", (home / "config").c_str(), true);
    g_setenv("GSETTINGS_BACKEND", "memory", true);
    if (gtk_init_check()) {
        assert(home == g_get_home_dir());
        g_object_set(gtk_settings_get_default(), "gtk-enable-animations", false, nullptr);
        ofstream(root / "alpha.txt") << "alpha";
        ofstream(root / "beta.log") << "beta";
        ofstream(root / ".hidden") << "dot";
        ofstream(root / "dest/existing") << "existing";
        fs::create_symlink(root / "alpha.txt", root / "alias");
        navigation(root);
        edits(root);
        clipboard(root);
        path_actions(root);
        conflicts(home, false);
        conflicts(home, true);
        readonly(root);
        drop_file(root);
        changed_directory(root);
    }
    fs::current_path("/");
    fs::remove_all(home);
}
