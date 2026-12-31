#include "excerpt_ui.hpp"
#include "file_access.hpp"
#include "ui.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <gtksourceview/gtksource.h>
#include <optional>
#include <string_view>

namespace {
using namespace std;
using namespace temper;
namespace fs = std::filesystem;

void wait_for(auto ready, const string &what) {
    auto end = g_get_monotonic_time() + 8 * G_USEC_PER_SEC;
    while (!ready()) {
        if (g_get_monotonic_time() >= end)
            g_error("Source preview timed out waiting for %s", what.c_str());
        g_main_context_iteration(nullptr, false);
        g_usleep(1000);
    }
}

GtkWidget *find(GtkWidget *w, GType type, string_view text = {}) {
    if (g_type_is_a(G_OBJECT_TYPE(w), type)) {
        if (text.empty())
            return w;
        if (GTK_IS_LABEL(w) && string_view(gtk_label_get_text(GTK_LABEL(w))).find(text) != string_view::npos)
            return w;
        auto *name = GTK_IS_BUTTON(w)        ? gtk_button_get_label(GTK_BUTTON(w))
                     : GTK_IS_MENU_BUTTON(w) ? gtk_menu_button_get_label(GTK_MENU_BUTTON(w))
                                             : nullptr;
        if (name && name == text)
            return w;
    }
    for (auto *child = gtk_widget_get_first_child(w); child; child = gtk_widget_get_next_sibling(child))
        if (!GTK_IS_POPOVER(child))
            if (auto *match = find(child, type, text))
                return match;
    return nullptr;
}

string copied(GtkWidget *owner) {
    optional<string> result;
    gdk_clipboard_read_text_async(
        gtk_widget_get_clipboard(owner), nullptr,
        [](GObject *source, GAsyncResult *res, gpointer data) {
            g_autofree char *text = gdk_clipboard_read_text_finish(GDK_CLIPBOARD(source), res, nullptr);
            assert(text);
            *static_cast<optional<string> *>(data) = text;
        },
        &result);
    wait_for([&] { return result.has_value(); }, "clipboard");
    return *result;
}

struct Preview {
    GtkWidget *window{}, *view{};
    GtkTextBuffer *buffer{};
    GtkMenuButton *menu{};
    GtkEventController *keys{};

    Preview(GtkWindow *parent, const string &path) {
        local::preview_selected_file(parent, path);
        auto *windows = gtk_window_get_toplevels();
        for (guint i = 0; i < g_list_model_get_n_items(windows); ++i) {
            g_autoptr(GtkWindow) w = GTK_WINDOW(g_list_model_get_item(windows, i));
            if (gtk_window_get_transient_for(w) == parent &&
                !g_strcmp0(gtk_window_get_title(w), "Local source preview") &&
                find(GTK_WIDGET(w), GTK_TYPE_LABEL, path))
                window = GTK_WIDGET(w);
        }
        assert(window);
        view = find(window, GTK_TYPE_TEXT_VIEW);
        assert(view && !gtk_text_view_get_editable(GTK_TEXT_VIEW(view)));
        buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
        menu = GTK_MENU_BUTTON(find(window, GTK_TYPE_MENU_BUTTON, "Excerpts"));
        assert(menu);
        wait_for(
            [&] {
                return find(window, GTK_TYPE_BUTTON, "Reload") && gtk_widget_get_mapped(view) &&
                       gtk_widget_get_width(view);
            },
            "loaded file");
        g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(view);
        for (guint i = 0; i < g_list_model_get_n_items(controllers); ++i) {
            g_autoptr(GtkEventController) c = GTK_EVENT_CONTROLLER(g_list_model_get_item(controllers, i));
            if (GTK_IS_EVENT_CONTROLLER_KEY(c) &&
                gtk_event_controller_get_propagation_phase(c) == GTK_PHASE_CAPTURE) {
                keys = c;
                break;
            }
        }
    }
    void close() { gtk_window_destroy(GTK_WINDOW(window)); }
    void expect(const string &text) {
        wait_for([&] { return find(window, GTK_TYPE_LABEL, text); }, text);
    }
    GtkWidget *popup() {
        assert(gtk_widget_get_mapped(GTK_WIDGET(menu)) && gtk_widget_is_sensitive(GTK_WIDGET(menu)));
        gtk_menu_button_popup(menu);
        return gtk_popover_get_child(gtk_menu_button_get_popover(menu));
    }
    void click(const char *name, const string &status = {}) {
        auto *item = find(popup(), GTK_TYPE_BUTTON, name);
        if (!item || !gtk_widget_is_sensitive(item))
            g_error("Missing Excerpts action: %s", name);
        g_signal_emit_by_name(item, "clicked");
        if (!status.empty())
            expect(status);
    }
    void focus() {
        gtk_window_present(GTK_WINDOW(window));
        gtk_widget_grab_focus(view);
        gdk_toplevel_focus(GDK_TOPLEVEL(gtk_native_get_surface(GTK_NATIVE(window))), GDK_CURRENT_TIME);
        wait_for([&] { return gtk_widget_has_focus(view); }, "text focus");
    }
    bool key(guint keyval, GdkModifierType mods = {}, bool release = true) {
        assert(keys);
        if (!gtk_widget_has_focus(view))
            focus();
        gboolean handled = false;
        g_signal_emit_by_name(keys, "key-pressed", keyval, keyval, mods, &handled);
        if (release)
            g_signal_emit_by_name(keys, "key-released", keyval, keyval, mods);
        return handled;
    }
    GtkTextIter line(int n) {
        GtkTextIter pos;
        assert(gtk_text_buffer_get_iter_at_line(buffer, &pos, n - 1));
        return pos;
    }
};

void check_find(GtkWindow *parent, const string &path) {
    ofstream(path) << "start\naAa aa a\n中文 a\n";
    Preview p(parent, path);
    auto *table = gtk_text_buffer_get_tag_table(p.buffer);
    auto *match = gtk_text_tag_table_lookup(table, "preview-match");
    auto *current = gtk_text_tag_table_lookup(table, "preview-current");
    assert(match && current);
    auto tagged = [&](GtkTextTag *tag, int row, int offset) {
        auto it = p.line(row);
        gtk_text_iter_set_line_offset(&it, offset);
        return gtk_text_iter_has_tag(&it, tag);
    };
    auto clear = [&] {
        for (auto *tag : {match, current}) {
            auto it = p.line(1);
            assert(!gtk_text_iter_has_tag(&it, tag) && !gtk_text_iter_forward_to_tag_toggle(&it, tag));
        }
    };
    // The preview window owns Find. The separate view shortcuts own excerpts.
    g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(p.window);
    auto press = [&](guint key, GdkModifierType mods = {}) {
        for (guint i = 0; i < g_list_model_get_n_items(controllers); ++i) {
            g_autoptr(GtkEventController) c = GTK_EVENT_CONTROLLER(g_list_model_get_item(controllers, i));
            if (!GTK_IS_EVENT_CONTROLLER_KEY(c) ||
                gtk_event_controller_get_propagation_phase(c) != GTK_PHASE_CAPTURE)
                continue;
            gboolean handled = false;
            g_signal_emit_by_name(c, "key-pressed", key, key, mods, &handled);
            if (handled)
                return;
        }
        g_error("Unhandled preview shortcut %u", key);
    };
    press('f', GDK_CONTROL_MASK);
    auto *focus = gtk_window_get_focus(GTK_WINDOW(p.window));
    auto *query = GTK_EDITABLE(gtk_widget_get_ancestor(focus, GTK_TYPE_ENTRY));
    assert(query);
    auto *prev = find(p.window, GTK_TYPE_BUTTON, "Prev");
    auto *next = find(p.window, GTK_TYPE_BUTTON, "Next");
    assert(prev && next);
    gtk_editable_set_text(query, "a");
    p.expect("1 / 7");
    assert(gtk_widget_get_sensitive(prev) && gtk_widget_get_sensitive(next));
    assert(tagged(current, 1, 2) && tagged(match, 2, 0) && !tagged(match, 2, 1));
    assert(tagged(match, 3, 3) && !tagged(current, 3, 3));
    press('w', GDK_ALT_MASK);
    p.expect("1 / 2");
    assert(!tagged(match, 1, 2) && !tagged(current, 1, 2) && tagged(current, 2, 7));
    press('w', GDK_ALT_MASK);
    press('a', GDK_ALT_MASK);
    p.expect("7 / 8");
    assert(tagged(match, 2, 1));
    press(GDK_KEY_F3, GDK_SHIFT_MASK);
    assert(tagged(current, 2, 5) && !tagged(current, 2, 4));
    press(GDK_KEY_F3, GDK_SHIFT_MASK);
    assert(tagged(current, 2, 4) && !tagged(current, 2, 5) && tagged(match, 2, 5));
    press(GDK_KEY_End, GDK_CONTROL_MASK);
    assert(tagged(current, 3, 3) && gtk_text_buffer_get_has_selection(p.buffer));
    press('c', GDK_ALT_MASK);
    assert(copied(p.view) == path + ":3:4");
    p.expect("8 / 8");
    press('l', GDK_ALT_MASK);
    assert(copied(p.view) == "中文 a");
    press(GDK_KEY_Escape);
    clear();
    assert(gtk_text_buffer_get_has_selection(p.buffer));
    press('f', GDK_CONTROL_MASK);
    assert(tagged(match, 2, 1));
    ofstream(path) << "zero\n猫 a\n";
    press('r', GDK_CONTROL_MASK);
    p.expect("1 / 1");
    assert(!tagged(match, 1, 2) && tagged(current, 2, 2));
    gtk_editable_set_text(query, "absent");
    p.expect("No matches");
    assert(!gtk_widget_get_sensitive(prev) && !gtk_widget_get_sensitive(next));
    clear();
    gtk_editable_set_text(query, "a");
    ofstream(path) << string(5000, 'a');
    press('r', GDK_CONTROL_MASK);
    p.expect("/ 4096+");
    press(GDK_KEY_End, GDK_CONTROL_MASK);
    assert(tagged(match, 1, 0) && tagged(current, 1, 4095) && !tagged(match, 1, 4096));
    auto *toggle = find(p.window, GTK_TYPE_TOGGLE_BUTTON, "Wrap");
    assert(toggle && gtk_widget_get_visible(toggle));
    assert(!gtk_widget_get_visible(find(p.window, GTK_TYPE_TOGGLE_BUTTON, "Rendered")));
    auto *view = GTK_TEXT_VIEW(p.view);
    auto visible = [&] {
        auto it = p.line(1);
        gtk_text_iter_set_line_offset(&it, 4095);
        GdkRectangle cell, viewport;
        gtk_text_view_get_iter_location(view, &it, &cell);
        gtk_text_view_get_visible_rect(view, &viewport);
        bool wrapped = gtk_text_view_get_wrap_mode(view) == GTK_WRAP_WORD_CHAR;
        return (wrapped ? viewport.y > 0 : viewport.x > 0) &&
               gdk_rectangle_intersect(&cell, &viewport, nullptr);
    };
    assert(gtk_text_view_get_wrap_mode(view) == GTK_WRAP_NONE);
    wait_for(visible, "far right result");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(toggle), true);
    assert(gtk_text_view_get_wrap_mode(view) == GTK_WRAP_WORD_CHAR);
    assert(!gtk_source_view_get_show_line_numbers(GTK_SOURCE_VIEW(view)));
    wait_for(visible, "wrapped result");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(toggle), false);
    assert(gtk_source_view_get_show_line_numbers(GTK_SOURCE_VIEW(view)));
    wait_for(visible, "unwrapped result");
    assert(tagged(current, 1, 4095) && gtk_text_buffer_get_has_selection(p.buffer));
    gtk_editable_set_text(query, string(257, 'a').c_str());
    p.expect("at most 256");
    clear();
    assert(!gtk_widget_get_sensitive(next));
    gtk_editable_set_text(query, "a\na");
    p.expect("at most 256");
    clear();
    gtk_editable_set_text(query, string(256, 'a').c_str());
    assert(gtk_widget_get_sensitive(next) && tagged(match, 1, 0));
    gtk_editable_set_text(query, "");
    clear();
    assert(!gtk_widget_get_sensitive(prev) && !gtk_widget_get_sensitive(next));
    p.close();
}

void check_reload(GtkWindow *parent, const string &path) {
    ofstream(path) << "甲\n乙\n";
    Preview p(parent, path);
    p.expect("8 B");
    p.expect("3 lines");
    auto *go = GTK_EDITABLE(find(p.window, GTK_TYPE_ENTRY));
    auto *wrap = GTK_TOGGLE_BUTTON(find(p.window, GTK_TYPE_TOGGLE_BUTTON, "Wrap"));
    auto *reload = find(p.window, GTK_TYPE_BUTTON, "Reload");
    assert(go && wrap && reload);
    auto fresh = [&](bool lose_primary = false) {
        g_signal_emit_by_name(reload, "clicked");
        if (lose_primary) {
            GtkTextIter cursor;
            gtk_text_buffer_get_iter_at_mark(p.buffer, &cursor, gtk_text_buffer_get_insert(p.buffer));
            gtk_text_buffer_place_cursor(p.buffer, &cursor);
        }
        wait_for([&] { return gtk_widget_get_sensitive(reload); }, "reload finished");
    };
    auto jump = [&](const char *pos) {
        gtk_editable_set_text(go, pos);
        g_signal_emit_by_name(go, "activate");
    };
    jump("4");
    p.expect("from 1 to 3");
    jump("1-2");
    p.expect("Line 1-2");
    gtk_toggle_button_set_active(wrap, true);
    p.focus();
    auto a = p.line(1), b = p.line(2);
    gtk_text_buffer_select_range(p.buffer, &a, &b);
    fresh(true);
    assert(gtk_toggle_button_get_active(wrap));
    assert(gtk_text_buffer_get_selection_bounds(p.buffer, &a, &b));
    assert(gtk_text_iter_get_offset(&a) == 0 && gtk_text_iter_get_offset(&b) == 2);
    assert(string(gtk_editable_get_text(go)) == "1-2");
    fs::rename(path, path + ".bak");
    fresh(true);
    assert(gtk_text_buffer_get_selection_bounds(p.buffer, &a, &b));
    assert(gtk_text_iter_get_offset(&a) == 0 && gtk_text_iter_get_offset(&b) == 2);
    auto *notice = find(p.window, GTK_TYPE_LABEL, "Showing the last preview");
    assert(notice && gtk_widget_get_visible(notice));
    jump("2");
    p.expect("Line 2");
    assert(gtk_widget_get_visible(notice));
    ofstream(path) << string(1024, 'x');
    fresh();
    assert(!gtk_widget_get_visible(notice));
    p.expect("1.0 KiB");
    assert(!gtk_text_buffer_get_has_selection(p.buffer));
    assert(gtk_toggle_button_get_active(wrap));
    p.close();
}

void exercise(const fs::path &root) {
    string alpha = root / "A file.cpp", beta = root / "B.py", empty = root / "empty.txt";
    string dir = ui::take(g_uri_escape_string(root.c_str(), "/", true));
    ofstream(alpha) << "first\r\n\tα = 1;\r\n  next();\r\nlast\r\n";
    ofstream(beta) << "unused\nprint('猫')";
    ofstream(empty).close();
    auto *parent = GTK_WINDOW(gtk_window_new());
    auto *row = ui::row();
    auto *one = ui::add(row, ui::label("one"));
    auto *two = ui::add(row, ui::label("two"));
    gtk_window_set_child(parent, row);
    gtk_window_present(parent);
    excerpt::focus(parent, one);
    check_find(parent, root / "find.py");
    check_reload(parent, root / "reload.txt");
    ui::copy(one, "unchanged");

    // A selection can move to the right offset yet remain outside the
    // window if the text view does not own the vertical adjustment.
    string script = root / "timetable.py";
    string timetable;
    for (int n = 1; n <= 500; ++n)
        timetable += n == 490 ? "def 发车():\n" : "# platform " + to_string(n) + "\n";
    ofstream(script) << timetable;
    Preview long_file(parent, script);
    assert(GTK_SOURCE_IS_VIEW(long_file.view));
    assert(gtk_source_view_get_show_line_numbers(GTK_SOURCE_VIEW(long_file.view)));
    assert(gtk_source_buffer_get_language(GTK_SOURCE_BUFFER(long_file.buffer)));
    assert(!gtk_text_buffer_get_enable_undo(long_file.buffer));
    auto *scroller = gtk_widget_get_ancestor(long_file.view, GTK_TYPE_SCROLLED_WINDOW);
    assert(scroller && gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(long_file.view)) ==
                           gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroller)));
    auto *go = find(long_file.window, GTK_TYPE_ENTRY);
    assert(go);
    gtk_widget_grab_focus(go);
    gtk_editable_set_text(GTK_EDITABLE(go), "490");
    g_signal_emit_by_name(go, "activate");
    long_file.expect("Line 490");
    wait_for(
        [&] {
            auto pos = long_file.line(490);
            auto *view = GTK_TEXT_VIEW(long_file.view);
            GdkRectangle rect, visible;
            gtk_text_view_get_iter_location(view, &pos, &rect);
            gtk_text_view_get_visible_rect(view, &visible);
            return visible.y > 0 && visible.height <= gtk_widget_get_height(long_file.window) &&
                   rect.height > 0 && rect.y >= visible.y &&
                   rect.y + rect.height <= visible.y + visible.height;
        },
        "line 490 in visible window");
    long_file.close();

    Preview a(parent, alpha);
    // Partial first line and an endpoint at the very start of the next line.
    auto start = a.line(2), end = a.line(4);
    gtk_text_iter_forward_chars(&start, 2);
    gtk_text_buffer_select_range(a.buffer, &end, &start);
    a.click("Add  a", "1 excerpt of 8");
    assert(copied(one) == "unchanged" && gtk_text_buffer_get_has_selection(a.buffer));
    a.click("Markdown  x", "Copied Markdown");
    string markdown = "[A file.cpp:2-3](" + dir + "/A%20file.cpp#L2-L3)\n\n```cpp\n\tα = 1;\n  next();\n```";
    assert(copied(one) == markdown);
    a.focus();
    auto cursor = a.line(4);
    gtk_text_buffer_place_cursor(a.buffer, &cursor);
    assert(!a.key('r', GDK_CONTROL_MASK) && !a.key('v'));
    assert(a.key('r'));
    a.expect("Copied source lines");
    assert(copied(one) == "last");
    gtk_text_buffer_get_end_iter(a.buffer, &cursor);
    gtk_text_buffer_place_cursor(a.buffer, &cursor);
    assert(a.key('y'));
    a.expect("without a line number");
    auto file_link = copied(one);
    assert(file_link == "[A file.cpp](" + dir + "/A%20file.cpp)");
    assert(a.key('x'));
    a.expect("valid range");
    assert(copied(one) == file_link);

    // A delayed copy loses to newer clipboard contents, even in the same pane.
    a.click("Links  l");
    ui::copy(one, "newer");
    a.expect("Skipped copy");
    assert(copied(one) == "newer");

    // A preview launched by a transient dialog such as Quick Select must
    // inherit the pane's collection and its disabled state.
    auto *nested = GTK_WINDOW(gtk_window_new());
    gtk_window_set_transient_for(nested, parent);
    gtk_window_present(nested);
    Preview child(nested, beta);
    child.click("Check  i", "Checked 1 excerpt.");
    child.close();

    Preview b(parent, beta);
    auto *item = find(b.popup(), GTK_TYPE_LABEL, "A file.cpp:2–3");
    assert(item);
    auto *button = gtk_widget_get_ancestor(item, GTK_TYPE_BUTTON);
    assert(button && gtk_widget_is_sensitive(button));
    g_signal_emit_by_name(button, "clicked");
    b.expect("Excerpt 1 copied");
    assert(copied(one) == "File 1 · A file.cpp:2-3\n\n```cpp\n\tα = 1;\n  next();\n```");
    b.focus();
    cursor = b.line(2);
    gtk_text_buffer_place_cursor(b.buffer, &cursor);
    // A queued copy must include the preceding addition, even before its completion.
    assert(b.key('a') && b.key('0'));
    b.expect("Copied merged excerpts");
    auto combined = copied(one);
    assert(combined.find(root.string()) == string::npos &&
           combined.find("α = 1;") < combined.find("print('猫')"));
    assert(combined.find("print('猫')") != string::npos && combined.find("unused") == string::npos);
    assert(b.key('u', {}, false) && b.key('u') && b.key('i'));
    b.expect("Checked 1 excerpt.");
    b.click("Add  a", "2 excerpts of 8");
    b.click("Markdown  w", "Copied excerpts with local paths");
    assert(copied(one) == markdown + "\n\n[B.py:2](" + dir + "/B.py#L2)\n\n```python\nprint('猫')\n```");

    // Neither an in-flight copy nor a newly requested copy may cross owners.
    ui::copy(one, "unchanged");
    b.click("Links  l");
    excerpt::focus(parent, two);
    a.click("Markdown  w", "original non-private pane");
    Preview c(parent, empty);
    c.expect("Empty file");
    c.click("Links  l", "No excerpts collected");
    assert(copied(one) == "unchanged" && !find(c.popup(), GTK_TYPE_LABEL, "A file.cpp"));
    gtk_menu_button_popdown(c.menu);
    c.click("Link  y", "without a line number");
    assert(copied(one) == "[empty.txt](" + dir + "/empty.txt)");
    c.close();

    excerpt::focus(parent, one);
    ui::copy(one, "unchanged");
    ofstream(alpha) << "first\nchanged\n  next();\nlast\n";
    cursor = a.line(2);
    gtk_text_buffer_place_cursor(a.buffer, &cursor);
    a.click("Code  r", "Source lines have changed");
    assert(copied(one) == "unchanged");
    b.click("Markdown  w", "Source lines have changed");
    assert(copied(one) == "unchanged");
    b.click("Remove stale  g", "Removed 1 excerpt");
    // The next check uses the same queue, so it also waits for the cancelled copy.
    b.click("Code  r");
    b.close();
    a.click("Check  i", "Checked 1 excerpt.");
    assert(copied(one) == "unchanged");

    a.click("Markdown  w");
    excerpt::clear(one);
    excerpt::focus(parent, nullptr);
    a.click("Links  l", "original non-private pane");
    Preview disabled(nested, beta);
    assert(!gtk_widget_get_visible(GTK_WIDGET(disabled.menu)));
    disabled.close();
    gtk_window_destroy(nested);
    excerpt::focus(parent, one);
    Preview fresh(parent, beta);
    fresh.click("Markdown  w", "No excerpts collected");
    fresh.click("Add  a", "1 excerpt of 8");
    fresh.click("Remove last  u", "Removed the last excerpt");
    fresh.click("Add  a", "1 excerpt of 8");
    fresh.click("Clear  z", "Cleared the collection");
    fresh.click("Links  l", "No excerpts collected");
    assert(copied(one) == "unchanged");
    gtk_window_destroy(parent);
}
} // namespace

int main() {
    if (!gtk_init_check())
        return 0;
    g_object_set(gtk_settings_get_default(), "gtk-enable-animations", false, nullptr);
    g_autofree char *dir = g_dir_make_tmp("temper-excerpts-XXXXXX", nullptr);
    assert(dir);
    auto root = fs::canonical(dir);
    exercise(root);
    fs::remove_all(root);
}
