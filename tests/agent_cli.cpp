#include "agent_cli.hpp"
#include "managed.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <unistd.h>

using namespace std;
namespace fs = std::filesystem;
using Args = vector<string>;

namespace {
void script(const fs::path &path, const string &source) {
    ofstream(path) << "#!/bin/sh\n" << source;
    fs::permissions(path, fs::perms::owner_all);
}

void test_cli(const fs::path &dir) {
    auto cwd = fs::current_path();
    auto tools = dir / "tools 中文 $bin";
    auto shadow = dir / "relative";
    auto bad = dir / "bad";
    fs::create_directory(tools);
    fs::create_directory(shadow);
    fs::create_directories(bad / "agy");
    script(dir / "codex", "exit 1\n");
    script(shadow / "agy", "exit 1\n");
    ofstream(bad / "codex") << "not an executable";
    fs::current_path(dir);
    auto reject = [](const string &name) {
        try {
            temper::agent_cli(name, true);
            assert(false);
        } catch (const exception &) {
        }
    };
    auto search = ":.:relative:" + bad.string() + ":";
    g_setenv("PATH", search.c_str(), true);
    reject("codex");
    reject("agy");

    script(tools / "launcher", "exit 1\n");
    fs::create_symlink("launcher", tools / "codex");
    script(tools / "agy", "exit 1\n");
    g_setenv("PATH", (search + tools.string()).c_str(), true);
    auto codex = (tools / "codex").string();
    auto agy = (tools / "agy").string();
    assert(temper::agent_cli("codex", false) == Args{codex});
    assert(temper::agent_cli("agy", false) == Args{agy});
    assert(temper::agent_cli("codex", true) == Args({codex, "resume", "--last"}));
    assert(temper::agent_cli("agy", true) == Args({agy, "--continue"}));
    reject(codex);
    reject("codex resume");
    reject("../agy");
    reject("claude");
    fs::current_path(cwd);
}

GtkWidget *find_widget(GtkWidget *root, GType type, const char *text = nullptr) {
    if (g_type_is_a(G_OBJECT_TYPE(root), type) &&
        (!text || g_strcmp0(text, GTK_IS_LABEL(root) ? gtk_label_get_text(GTK_LABEL(root))
                                                     : gtk_button_get_label(GTK_BUTTON(root))) == 0))
        return root;
    for (auto *w = gtk_widget_get_first_child(root); w; w = gtk_widget_get_next_sibling(w))
        if (auto *found = find_widget(w, type, text))
            return found;
    return nullptr;
}

bool wait_until(function<bool()> ready) {
    auto end = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
    while (!ready() && g_get_monotonic_time() < end) {
        while (g_main_context_iteration(nullptr, false)) {
        }
        g_usleep(10000);
    }
    return ready();
}

void test_picker(const fs::path &dir) {
    auto tmux = (dir / "tmux").string();
    string run = "temper-11abc123-1111-4222-8333-444444444444-636f646578-e58f91e5b883";
    auto socket = "temper-" + to_string(getuid());
    script(tmux, R"SH(set -eu
[ "$#" = 7 ] && [ "$1" = "-L" ] && [ "$2" = "$TEMPER_TEST_SOCKET" ] &&
[ "$3" = "-f" ] && [ "$4" = "/dev/null" ] && [ "$5" = "list-sessions" ] &&
[ "$6" = "-F" ] && [ "$7" = "#{session_name} #{session_attached}" ] || exit 1
printf '%s\n' "$TEMPER_TEST_RUN 0" \
 'temper-11abc123-1111-4222-8333-444444444445-616779-4f74686572 0' \
 'temper-11abc123-1111-4222-8333-444444444446-636f646578-4c697665 1' \
 'temper-11abc123-1111-4222-8333-444444444447-616779-0a 0' \
 'unrelated 0'
)SH");
    // Isolate the mock completely. No lookup can reach an installed tmux.
    g_setenv("PATH", dir.c_str(), true);
    g_setenv("GTK_A11Y", "none", true);
    g_setenv("TEMPER_TEST_SOCKET", socket.c_str(), true);
    g_setenv("TEMPER_TEST_RUN", run.c_str(), true);
    if (!gtk_init_check())
        return;
    auto *parent = GTK_WINDOW(gtk_window_new());
    Args callback;
    temper::choose_managed(parent, "CoDeX 发布 11ABC", [&](Args args) { callback = move(args); });
    auto *windows = gtk_window_get_toplevels();
    GtkWidget *panel = nullptr;
    for (guint i = 0; i < g_list_model_get_n_items(windows); ++i) {
        auto *item = GTK_WINDOW(g_list_model_get_item(windows, i));
        if (gtk_window_get_transient_for(item) == parent)
            panel = GTK_WIDGET(item);
        g_object_unref(item);
    }
    assert(panel);
    auto *query = GTK_EDITABLE(find_widget(panel, GTK_TYPE_SEARCH_ENTRY));
    assert(query);
    auto label = [&](const char *text) { return find_widget(panel, GTK_TYPE_LABEL, text); };
    assert(wait_until([&] { return label("1 detached session"); }));
    assert(label("发布") && !label("Other") && !label("Live") && callback.empty());
    gtk_editable_set_text(query, "");
    assert(wait_until([&] { return label("2 detached sessions"); }));
    assert(label("发布") && label("Other") && !label("Live"));
    gtk_editable_set_text(query, "no matches");
    assert(wait_until([&] { return !find_widget(panel, GTK_TYPE_BUTTON, "Attach"); }));
    gtk_editable_set_text(query, "发布");
    g_signal_emit_by_name(find_widget(panel, GTK_TYPE_BUTTON, "Refresh"), "clicked");
    assert(wait_until([&] { return label("1 detached session"); }));
    assert(label("发布") && callback.empty());
    g_signal_emit_by_name(find_widget(panel, GTK_TYPE_BUTTON, "Attach"), "clicked");
    Args expected{"/usr/bin/env",
                  "-u",
                  "TMUX",
                  "-u",
                  "TMUX_PANE",
                  tmux,
                  "-L",
                  socket,
                  "-f",
                  "/dev/null",
                  "if-shell",
                  "-F",
                  "-t",
                  "=" + run + ":",
                  "#{==:#{session_attached},0}",
                  "attach-session -t =" + run,
                  "display-message -p 'Session no longer available'"};
    assert(callback == expected);
    gtk_window_destroy(parent);
}
} // namespace

int main() {
    auto *raw = g_dir_make_tmp("temper-agent-XXXXXX", nullptr);
    assert(raw);
    fs::path dir(raw);
    g_free(raw);
    test_cli(dir);
    test_picker(dir);
    fs::remove_all(dir);
}
