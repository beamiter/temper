#include "ide_build.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <sys/stat.h>

namespace {
GtkWidget *lookup(GtkWidget *parent, GType type, std::string_view label = {}) {
    if (g_type_is_a(G_OBJECT_TYPE(parent), type) &&
        (label.empty() || (GTK_IS_BUTTON(parent) && gtk_button_get_label(GTK_BUTTON(parent)) &&
                           gtk_button_get_label(GTK_BUTTON(parent)) == label)))
        return parent;
    for (auto *child = gtk_widget_get_first_child(parent); child; child = gtk_widget_get_next_sibling(child))
        if (auto *match = lookup(child, type, label))
            return match;
    return nullptr;
}

void parse_diagnostics(const std::string &root) {
    using namespace temper;
    namespace fs = std::filesystem;
    fs::create_directory(root + "/src");
    std::ofstream(root + "/src/文.cpp") << "a\nb\n";
    fs::create_symlink(root + "/main file.cpp", root + "/alias");
    fs::create_directory_symlink(root + "/src", root + "/link");
    assert(!mkfifo((root + "/pipe").c_str(), 0600));
    auto parsed = build_diagnostics(
        root, "not a diagnostic\n"
              "\x1b[01m\x1b[K./src/文.cpp:2:8:\x1b[m\x1b[K \x1b[31merror:\x1b[0m 原因\tA\r\n"
              "main file.cpp:7: warning: a second message\nmain file.cpp:8");
    assert(!parsed.truncated && parsed.items.size() == 3);
    auto &first = parsed.items[0];
    assert(first.path == root + "/src/文.cpp" && first.line == 2 && first.column == 8);
    assert(first.snippet == "error: 原因 A");
    assert(!parsed.items[1].column && parsed.items[1].snippet == "warning: a second message");
    assert(parsed.items[2].snippet.empty());
    for (auto *bad :
         {"alias:1", "link/文.cpp:2:3", "src/../main file.cpp:3", "pipe:1", "main file.cpp:1: message\x1b[2J",
          "\x1b]8;;file:1\x07main file.cpp:1", "main file.cpp:1: \u202econtrol", "main file.cpp:1: \xff",
          "main file.cpp:1:\rhidden", "main file.cpp:1: \x1b[31", "main file.cpp:1:2147483648: fails"})
        assert(build_diagnostics(root, bad).items.empty());
    std::string bad = "main file.cpp:1: text";
    bad += '\0';
    assert(build_diagnostics(root, bad).items.empty());
    auto clipped = build_diagnostics(root, "main file.cpp:1\nmain file.cpp:2", true);
    assert(clipped.truncated && clipped.items.size() == 1 && clipped.items[0].line == 2);
    auto long_text = build_diagnostics(root, "main file.cpp:5: " + std::string(252, 'x') + "中文");
    assert(long_text.truncated && long_text.items.size() == 1);
    const auto &snippet = long_text.items.front().snippet;
    assert(snippet.size() <= 256 && snippet.ends_with("…") && g_utf8_validate(snippet.c_str(), -1, nullptr));
    std::string many;
    for (int i = 0; i < 49; ++i)
        many += "main file.cpp:9: message\n";
    auto capped = build_diagnostics(root, many);
    assert(capped.truncated && capped.items.size() == 48);
    fs::path deep(root);
    while (deep.string().size() < 805)
        deep /= std::string(40, 'd');
    fs::create_directories(deep);
    auto name = (deep / "file.cpp").string();
    std::ofstream(name) << "x\n";
    many.clear();
    for (int i = 0; i < 48; ++i)
        many += name + ":7: " + std::string(256, 'x') + "\n";
    capped = build_diagnostics(root, many);
    assert(capped.truncated && !capped.items.empty() && capped.items.size() < 48);
}

void wait_build(GtkWidget *cancel) {
    auto limit = g_get_monotonic_time() + 5000000;
    while (gtk_widget_get_sensitive(cancel) && g_get_monotonic_time() < limit) {
        g_main_context_iteration(nullptr, false);
        g_usleep(1000);
    }
    assert(!gtk_widget_get_sensitive(cancel));
}
} // namespace
int main() {
    namespace fs = std::filesystem;
    using namespace temper;
    auto *tmp = g_dir_make_tmp("temper-build-XXXXXX", nullptr);
    assert(tmp);
    std::string root(tmp);
    g_free(tmp);
    root = fs::canonical(root).string();
    std::ofstream(root + "/main file.cpp") << "int main() {}\n";
    std::ofstream(root + "/Makefile") << "all:\n\ttouch must-not-run\n";
    fs::create_symlink("/etc/hosts", root + "/outside");
    auto loc = build_location(root, "main file.cpp:1:4: warning: example");
    assert(loc && loc->path == root + "/main file.cpp" && loc->line == 1 && loc->column == 4);
    loc = build_location(root, root + "/main file.cpp:42: error");
    assert(loc && loc->line == 42 && !loc->column);
    for (auto *bad : {"outside:1", "/etc/hosts:2", "main file.cpp:0", "main file.cpp:4:0",
                      "main file.cpp:999999999999:", "main file.cpp:1:4junk", "missing:1", "."})
        assert(!build_location(root, bad));
    parse_diagnostics(root);
    if (gtk_init_check()) {
        bool jumped = false, available = false;
        unsigned calls = 0;
        std::vector<project_search::Match> sent;
        build_dialog(
            nullptr, root,
            [&](const BuildLocation &target) {
                jumped = target.line == 1 && target.column == 4;
                return true;
            },
            [&](const std::vector<project_search::Match> &items) {
                ++calls;
                sent = items;
                return available;
            });
        auto *window = GTK_WIDGET(g_list_model_get_item(gtk_window_get_toplevels(), 0));
        auto *command = GTK_EDITABLE(lookup(window, GTK_TYPE_ENTRY));
        auto *run = lookup(window, GTK_TYPE_BUTTON, "Run build");
        auto *cancel = lookup(window, GTK_TYPE_BUTTON, "Cancel");
        auto *send = lookup(window, GTK_TYPE_BUTTON, "Send to quickfix");
        assert(send && !gtk_widget_get_sensitive(send));
        assert(command && run && cancel && !gtk_widget_get_sensitive(cancel));
        assert(std::string(gtk_editable_get_text(command)) == "make" && !fs::exists(root + "/must-not-run"));
        gtk_editable_set_text(
            command,
            "head -c 200000 /dev/zero | tr '\\0' x; printf '\\nmain file.cpp:1:4: error\\n' >&2; exit 3");
        g_signal_emit_by_name(run, "clicked");
        assert(!gtk_widget_get_sensitive(send));
        wait_build(cancel);
        assert(gtk_widget_get_sensitive(send) && !calls);
        auto *link = lookup(window, GTK_TYPE_BUTTON, "main file.cpp:1:4");
        assert(link);
        auto *view = GTK_TEXT_VIEW(lookup(window, GTK_TYPE_TEXT_VIEW));
        assert(gtk_text_buffer_get_char_count(gtk_text_view_get_buffer(view)) <= 128 * 1024);
        g_signal_emit_by_name(link, "clicked");
        assert(jumped && !calls);
        fs::rename(root + "/main file.cpp", root + "/moved");
        fs::create_symlink(root + "/moved", root + "/main file.cpp");
        g_signal_emit_by_name(send, "clicked");
        assert(!calls);
        fs::remove(root + "/main file.cpp");
        fs::rename(root + "/moved", root + "/main file.cpp");
        g_signal_emit_by_name(send, "clicked");
        assert(calls == 1 && gtk_widget_get_visible(window));
        assert(sent.size() == 1 && sent[0].line == 1 && sent[0].column == 4 && sent[0].snippet == "error");
        gtk_editable_set_text(command, "sleep 15");
        g_signal_emit_by_name(run, "clicked");
        assert(gtk_widget_get_sensitive(cancel) && !gtk_widget_get_sensitive(send));
        g_signal_emit_by_name(cancel, "clicked");
        assert(!gtk_widget_get_sensitive(cancel));
        assert(!gtk_widget_get_sensitive(send) && calls == 1);
        available = true;
        gtk_editable_set_text(command, "printf 'src/文.cpp:2: warning: new build\\n'");
        g_signal_emit_by_name(run, "clicked");
        wait_build(cancel);
        assert(gtk_widget_get_sensitive(send) && calls == 1);
        g_signal_emit_by_name(send, "clicked");
        assert(calls == 2 && !gtk_widget_get_visible(window));
        assert(sent.size() == 1 && sent[0].path == root + "/src/文.cpp" && sent[0].line == 2);
        assert(sent[0].column == 1 && sent[0].snippet == "warning: new build");
        g_object_unref(window);
    }
    fs::remove_all(root);
}
