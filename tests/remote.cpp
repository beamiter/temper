#include "remote.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <functional>
#include <thread>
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
        auto text = GTK_IS_BUTTON(root) ? gtk_button_get_label(GTK_BUTTON(root))
                                        : gtk_label_get_text(GTK_LABEL(root));
        if (g_strcmp0(text, label) == 0)
            return root;
    }
    for (auto *w = gtk_widget_get_first_child(root); w; w = gtk_widget_get_next_sibling(w))
        if (auto *match = find(w, type, label))
            return match;
    return nullptr;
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
printf '%s\n' '{"event":"snapshot","protocol":1,"state":"viewing","catalog":{"session_id":"local","source_epoch":"42","source_id":4,"entries":[{"source_id":4,"label":"Screen"}]}}'
while IFS= read -r line; do
    printf '%s\n' "$line" >> "$TEMPER_TEST_VIEWER/input"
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
    click("Disconnect");
    assert(wait_until([&] { return fs::exists(dir / "closed"); }));
    gtk_window_destroy(GTK_WINDOW(panel));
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
    viewer_test();
}
