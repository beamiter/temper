#include "remote.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <functional>
#include <thread>
#if defined(GDK_WINDOWING_X11) && defined(__ELF__) && defined(__GNUC__)
#include <gdk/x11/gdkx.h>
#pragma weak XGetWindowAttributes
#endif
using namespace std::chrono_literals;
namespace {
bool wait_until(std::function<bool()> ready) {
    auto limit = std::chrono::steady_clock::now() + 5s;
    while (!ready() && std::chrono::steady_clock::now() < limit) {
        while (g_main_context_iteration(nullptr, false)) {
        }
        std::this_thread::sleep_for(15ms);
    }
    return ready();
}
GtkWidget *find(GtkWidget *root, GType type, const char *label = nullptr) {
    if (g_type_is_a(G_OBJECT_TYPE(root), type)) {
        if (!label)
            return root;
        auto text = GTK_IS_BUTTON(root)         ? gtk_button_get_label(GTK_BUTTON(root))
                    : GTK_IS_CHECK_BUTTON(root) ? gtk_check_button_get_label(GTK_CHECK_BUTTON(root))
                    : GTK_IS_DROP_DOWN(root)    ? gtk_widget_get_tooltip_text(root)
                                                : gtk_label_get_text(GTK_LABEL(root));
        if (g_strcmp0(text, label) == 0)
            return root;
    }
    for (auto *w = gtk_widget_get_first_child(root); w; w = gtk_widget_get_next_sibling(w))
        if (auto *match = find(w, type, label))
            return match;
    return nullptr;
}
void check_window(GtkWidget *panel, const std::string &argv) {
#if defined(GDK_WINDOWING_X11) && defined(__ELF__) && defined(__GNUC__)
    auto *display = gtk_widget_get_display(panel);
    auto prefix = std::string("--display\n") + gdk_display_get_name(display) + "\n--x11-parent-window\n";
    auto pos = argv.find(prefix);
    assert(pos != std::string::npos);
    auto xid = std::stoul(argv.substr(pos + prefix.size()));
    assert(xid && XGetWindowAttributes);
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    auto *x = gdk_x11_display_get_xdisplay(display);
    G_GNUC_END_IGNORE_DEPRECATIONS
    auto *area = find(panel, GTK_TYPE_DRAWING_AREA);
    assert(area);
    assert(wait_until([&] {
        XWindowAttributes attrs{};
        return XGetWindowAttributes(x, xid, &attrs) && attrs.map_state == IsViewable &&
               attrs.width == gtk_widget_get_width(area) * gtk_widget_get_scale_factor(area) &&
               attrs.height == gtk_widget_get_height(area) * gtk_widget_get_scale_factor(area) && attrs.y > 0;
    }));
#else
    (void)panel;
    (void)argv;
    assert(false);
#endif
}
void viewer_test() {
    namespace fs = std::filesystem;
    auto *folder = g_dir_make_tmp("temper-viewer-XXXXXX", nullptr);
    assert(folder);
    fs::path dir(folder);
    g_free(folder);
    auto helper = dir / "jwm-remote";
    std::ofstream(helper) << R"SH(#!/bin/sh
set -eu
printf '%s\n' "$@" > "$TEMPER_TEST_VIEWER/arguments"
case "$*" in
  *--clipboard*) extra=',"clipboard":{"mode":"all","direction":"both","file_limit_bytes":"2147483648"}' ;;
  *wayland*) extra=',"wayland_input":"available","wayland_source_control":true' ;;
  *) extra='' ;;
esac
printf '%s%s}\n' '{"event":"snapshot","protocol":1,"state":"viewing","catalog":{"session_id":"local","source_epoch":"42","source_id":4,"entries":[{"source_id":4,"label":"Screen"},{"source_id":7,"label":"Display"}]}' "$extra"
while IFS= read -r line; do
    printf '%s\n' "$line" >> "$TEMPER_TEST_VIEWER/input"
    case "$line" in
        *request_input*) printf '%s\n' '{"event":"snapshot","protocol":1,"state":"viewing","wayland_input":"active"}' ;;
    esac
done
touch "$TEMPER_TEST_VIEWER/closed"
)SH";
    fs::permissions(helper, fs::perms::owner_all);
    auto path = dir.string() + ":" + g_getenv("PATH");
    g_setenv("TEMPER_TEST_VIEWER", dir.c_str(), true);
    g_setenv("PATH", path.c_str(), true);
    if (!gtk_init_check()) {
        fs::remove_all(dir);
        return;
    }
    auto *parent = GTK_WINDOW(gtk_window_new());
    temper::remote_desktop(parent);
    GtkWidget *panel = nullptr;
    auto *windows = gtk_window_get_toplevels();
    for (guint i = 0; i < g_list_model_get_n_items(windows); ++i) {
        auto *item = GTK_WINDOW(g_list_model_get_item(windows, i));
        if (gtk_window_get_transient_for(item) == parent)
            panel = GTK_WIDGET(item);
        g_object_unref(item);
    }
    assert(panel);
    auto *address = find(panel, GTK_TYPE_ENTRY);
    assert(address);
    gtk_editable_set_text(GTK_EDITABLE(address), "example.invalid");
    auto click = [&](const char *name) {
        auto *w = find(panel, GTK_TYPE_BUTTON, name);
        assert(w && gtk_widget_is_sensitive(w));
        g_signal_emit_by_name(w, "clicked");
    };
    click("Connect");
    assert(wait_until([&] { return find(panel, GTK_TYPE_LABEL, "viewing") != nullptr; }));
    auto read = [&](const char *name) {
        std::ifstream file(dir / name);
        return std::string(std::istreambuf_iterator<char>(file), {});
    };
    assert(read("arguments") == "session\n--viewer-backend\nx11\n--scaling\nauto\n--\nexample.invalid\n");
    click("Switch source");
    assert(wait_until([&] { return read("input").find("\"source_id\":4") != std::string::npos; }));
    assert(read("input").find("\"source_epoch\":\"42\"") != std::string::npos);
    auto disconnect = [&] {
        click("Disconnect");
        assert(wait_until([&] { return fs::exists(dir / "closed"); }));
        fs::remove(dir / "closed");
    };
    disconnect();
    auto check = [&](const char *name) {
        auto *w = find(panel, GTK_TYPE_CHECK_BUTTON, name);
        assert(w);
        return GTK_CHECK_BUTTON(w);
    };
    auto *retry = check("Retry view-only X11 connections up to three times");
    auto *share = check("Share clipboard");
    auto *embed = check("Embed X11 viewer in this panel");
    gtk_check_button_set_active(retry, true);
    gtk_check_button_set_active(share, true);
    assert(!gtk_check_button_get_active(retry));
    click("Connect");
    assert(wait_until([&] { return find(panel, GTK_TYPE_LABEL, "viewing") != nullptr; }));
    assert(read("arguments")
               .find("--clipboard\n--clipboard-mode\ntext\n--clipboard-direction\nfrom-host\n--clipboard-"
                     "file-limit\n0\n") != std::string::npos);
    assert(read("arguments").find("--reconnect-attempts") == std::string::npos);
    disconnect();
    assert(!gtk_check_button_get_active(share));
    gtk_check_button_set_active(share, true);
    for (auto *name : {"Clipboard content", "Clipboard direction"})
        gtk_drop_down_set_selected(GTK_DROP_DOWN(find(panel, GTK_TYPE_DROP_DOWN, name)), 2);
    bool embedded = gtk_widget_get_visible(GTK_WIDGET(embed));
#if defined(GDK_WINDOWING_X11) && defined(__ELF__) && defined(__GNUC__)
    if (GDK_IS_X11_DISPLAY(gtk_widget_get_display(panel)))
        assert(embedded);
#endif
    gtk_check_button_set_active(embed, embedded);
    click("Connect");
    assert(wait_until([&] {
        return find(panel, GTK_TYPE_LABEL,
                    "Clipboard · Text, images and files · Both ways · File limit 2 GiB") != nullptr;
    }));
    auto args = read("arguments");
    assert(args.find("--clipboard\n--clipboard-mode\nall\n--clipboard-direction\nboth\n--clipboard-file-"
                     "limit\n2147483648\n") != std::string::npos);
    if (embedded)
        check_window(panel, args);
    disconnect();
    gtk_drop_down_set_selected(GTK_DROP_DOWN(find(panel, GTK_TYPE_DROP_DOWN)), 1);
    assert(!gtk_widget_get_visible(GTK_WIDGET(share)));
    gtk_check_button_set_active(check("Request keyboard and mouse access from host"), true);
    gtk_check_button_set_active(check("Modifier clicks and dragging"), true);
    click("Connect");
    assert(wait_until([&] { return find(panel, GTK_TYPE_LABEL, "viewing") != nullptr; }));
    assert(read("arguments") == "session\n--viewer-backend\nwayland\n--scaling\nauto\n--control\n--wayland-"
                                "gestures\n--\nexample.invalid\n");
    click("Request input");
    assert(
        wait_until([&] { return gtk_widget_is_sensitive(find(panel, GTK_TYPE_BUTTON, "Release input")); }));
    assert(
        read("input").find(
            R"("command":"request_input","selection":{"session_id":"local","source_epoch":"42","source_id":4})") !=
        std::string::npos);
    click("Release input");
    assert(wait_until([&] { return read("input").find("release_input") != std::string::npos; }));
    gtk_window_destroy(GTK_WINDOW(panel));
    assert(wait_until([&] { return fs::exists(dir / "closed"); }));
    gtk_window_destroy(parent);
    fs::remove_all(dir);
}
} // namespace
int main() {
    using temper::parse_viewer_event;
    assert(!parse_viewer_event("[]"));
    assert(!parse_viewer_event(R"({"event":"snapshot","protocol":2,"state":"ready"})"));
    assert(!parse_viewer_event(std::string(65536, 'x')));
    auto frame = parse_viewer_event(
        R"({"protocol":1,"event":"snapshot","state":"presenting","metrics":{"window_ms":1000,"presented_frames":30,"last_decoded_frame":{"codec":"AV1","encoded_dimensions":[800,600]}},"catalog":{"session_id":"s","source_epoch":"2","source_id":1,"entries":[{"source_id":1,"label":"Screen"}]}})");
    assert(frame && frame->sources.size() == 1 && frame->sources.front().label == "Screen");
    assert(frame->detail == "AV1  800 × 600   30 fps");
    assert(
        !parse_viewer_event(R"({"protocol":1,"event":"command_result","accepted":false})")->detail.empty());
    auto malformed = parse_viewer_event(
        R"({"protocol":1,"event":"snapshot","state":"viewing","metrics":{"window_ms":"xx","last_decoded_frame":{"encoded_dimensions":[{},false]}},"catalog":{"session_id":"s","source_epoch":"1","entries":[{"label":"bad","source_id":-1}]}})");
    assert(malformed && malformed->sources.empty());
    auto progress = parse_viewer_event(
        R"({"protocol":1,"event":"snapshot","state":"viewing","clipboard":{"mode":"all","direction":"from-host","file_limit_bytes":"18446744073709551615","transfer":{"direction":"from-host","kind":"files","bytes_processed":"9007199254740993","total_bytes":"9007199254741000"}}})");
    assert(progress && progress->clipboard ==
                           "Clipboard · Text, images and files · From host · File limit 18446744073709551615 "
                           "bytes\nReceiving files · 9007199254740993 / 9007199254741000 bytes processed");
    auto fixed = parse_viewer_event(
        R"({"protocol":1,"event":"snapshot","state":"viewing","wayland_input":"active","catalog":{"session_id":"s","source_epoch":"1","source_id":2,"entries":[{"label":"A","source_id":1},{"label":"B","source_id":2}]}})");
    assert(fixed && fixed->can_release && !fixed->can_request && fixed->sources.size() == 1 &&
           fixed->sources.front().id == 2);
    viewer_test();
}
