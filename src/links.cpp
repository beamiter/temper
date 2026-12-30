#include "links.hpp"
#include "files.hpp"
#include "quick.hpp"
#include "terminal.hpp"
#include "ui.hpp"

#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>

namespace temper {
namespace {
using namespace ui;
using std::string;

int match(VteTerminal *vte, const char *pattern) {
    auto *re = vte_regex_new_for_match(pattern, -1, VTE_REGEX_FLAGS_DEFAULT | PCRE2_MULTILINE, nullptr);
    if (!re)
        return -1;
    auto tag = vte_terminal_match_add_regex(vte, re, 0);
    vte_regex_unref(re);
    if (tag >= 0)
        vte_terminal_match_set_cursor_name(vte, tag, "pointer");
    return tag;
}

bool web_url(const string &uri) {
    if (uri.size() > 4096 || !safe_history_text(uri) || uri.find_first_of(" \\") != string::npos)
        return false;
    auto *parsed = g_uri_parse(uri.c_str(), G_URI_FLAGS_NONE, nullptr);
    if (!parsed)
        return false;
    auto *host = g_uri_get_host(parsed);
    bool allowed =
        (g_uri_is_valid(uri.c_str(), G_URI_FLAGS_NONE, nullptr) && host && *host &&
         !g_uri_get_userinfo(parsed) &&
         (g_str_equal(g_uri_get_scheme(parsed), "https") || g_str_equal(g_uri_get_scheme(parsed), "http")));
    g_uri_unref(parsed);
    return allowed;
}

void confirm_uri(GtkWindow *parent, const string &uri) {
    auto *body = pad(column(14), 18);
    auto *window = dialog(parent, "Open in browser?", 530, 190, body);
    auto *destination = gtk_label_new(uri.c_str());
    gtk_label_set_selectable(GTK_LABEL(destination), true);
    gtk_label_set_wrap(GTK_LABEL(destination), true);
    gtk_label_set_wrap_mode(GTK_LABEL(destination), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_xalign(GTK_LABEL(destination), 0);
    add(body, scroll(destination));
    auto *actions = add(body, row());
    gtk_widget_set_halign(actions, GTK_ALIGN_END);
    auto *cancel = add(actions, button("Cancel", [window] { gtk_window_destroy(window); }));
    add(actions, button("Open in browser", [parent, window, uri] {
            auto *launcher = gtk_uri_launcher_new(uri.c_str());
            gtk_uri_launcher_launch(launcher, parent, nullptr, nullptr, nullptr);
            g_object_unref(launcher);
            gtk_window_destroy(window);
        }));
    gtk_window_present(window);
    gtk_widget_grab_focus(cancel);
}

struct Links {
    GtkWindow *parent;
    std::weak_ptr<Terminal> source;
    int path_tag = -1;
};
void pressed(GtkGestureClick *gesture, int count, double x, double y, Links *links) {
    auto state = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(gesture));
    if (count != 1 || (state & gtk_accelerator_get_default_mod_mask()) != GDK_CONTROL_MASK)
        return;
    auto term = links->source.lock();
    if (!term || gtk_widget_get_root(term->widget()) != GTK_ROOT(links->parent))
        return;
    // OSC 8 labels can disagree with the URI. Show the actual destination,
    // never interpreting a non-web hyperlink as a local path.
    int tag = -1;
    string hit = take(vte_terminal_check_hyperlink_at(term->vte, x, y));
    if (hit.empty())
        hit = take(vte_terminal_check_match_at(term->vte, x, y, &tag));
    if (hit.size() > 4096 || !safe_history_text(hit))
        return;
    if (tag >= 0 && tag == links->path_tag) {
        auto items = scan_items(hit);
        if (items.size() != 1 || items.front().kind != "path")
            return;
        auto &item = items.front();
        string path = item.path;
        if (path.starts_with("~/"))
            path = string(g_get_home_dir()) + path.substr(1);
        if (!g_path_is_absolute(path.c_str()))
            path = term->cwd() + "/" + path;
        if (!safe_history_text(path))
            return;
        gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
        // Capture runs before VTE's ordinary focus handler. Select the source
        // pane before binding the preview to its excerpt collection.
        if (gtk_widget_grab_focus(term->widget()) && gtk_widget_has_focus(term->widget()))
            preview_file(links->parent, path, item.line > 0 ? item.line : 1, item.column);
    } else if (web_url(hit)) {
        gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
        confirm_uri(links->parent, hit);
    }
}

string shell_paths(GdkFileList *files) {
    string result;
    unsigned count = 0;
    for (auto *entry = gdk_file_list_get_files(files); entry; entry = entry->next) {
        auto *file = G_FILE(entry->data);
        if (++count > 128 || !g_file_is_native(file))
            return {};
        auto path = take(g_file_get_path(file));
        if (!g_path_is_absolute(path.c_str()) || !safe_history_text(path))
            return {};
        if (!result.empty())
            result.push_back(' ');
        result += take(g_shell_quote(path.c_str()));
        if (result.size() > 65536)
            return {};
    }
    return result;
}
gboolean drop(GtkDropTarget *, const GValue *value, double, double, Links *links) {
    auto term = links->source.lock();
    if (!term || !term->alive() || term->busy() || !G_VALUE_HOLDS(value, GDK_TYPE_FILE_LIST))
        return false;
    auto *files = static_cast<GdkFileList *>(g_value_get_boxed(value));
    if (!files)
        return false;
    auto paths = shell_paths(files);
    if (paths.empty())
        return false;
    gtk_widget_grab_focus(term->widget());
    term->paste(paths);
    return true;
}
} // namespace

void install_links(GtkWindow *parent, std::shared_ptr<Terminal> term, bool local) {
    auto *links = new Links{parent, term};
    g_object_set_data_full(G_OBJECT(term->widget()), "temper-links", links,
                           [](gpointer data) { delete static_cast<Links *>(data); });
    match(term->vte, R"re((?i)\bhttps?://[^\s<>"']{1,4095}(?<![.,;:!?)]))re");
    if (local) {
        links->path_tag = match(
            term->vte,
            R"re((?<![\w/:@.-])(?:[\pL\pN_~+.-]{0,255}/[\pL\pN_~+./-]{1,3839}|[\pL\pN_+-][\pL\pN_+.-]{0,255}\.[\pL\pN_]{1,16})(?::\d{1,9}(?::\d{1,9})?)?)re");
        auto *target = gtk_drop_target_new(GDK_TYPE_FILE_LIST, GDK_ACTION_COPY);
        g_signal_connect(target, "drop", G_CALLBACK(drop), links);
        gtk_widget_add_controller(term->widget(), GTK_EVENT_CONTROLLER(target));
    }
    auto *gesture = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(gesture), GDK_BUTTON_PRIMARY);
    gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(gesture), GTK_PHASE_CAPTURE);
    g_signal_connect(gesture, "pressed", G_CALLBACK(pressed), links);
    gtk_widget_add_controller(term->widget(), GTK_EVENT_CONTROLLER(gesture));
}
} // namespace temper
