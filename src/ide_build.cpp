#include "ide_build.hpp"
#include "ui.hpp"
#include <charconv>
#include <fcntl.h>
#include <filesystem>
#include <sys/wait.h>
#include <unistd.h>

namespace temper {
namespace {
using namespace std;
using namespace ui;
namespace fs = std::filesystem;

bool readable(string_view s) {
    if (!g_utf8_validate(s.data(), s.size(), nullptr))
        return false;
    for (const char *p = s.data(); p < s.data() + s.size(); p = g_utf8_next_char(p)) {
        gunichar c = g_utf8_get_char(p);
        if (g_unichar_iscntrl(c) || g_unichar_type(c) == G_UNICODE_FORMAT || c == 0x2028 || c == 0x2029)
            return false;
    }
    return true;
}

string suggestion(const string &root) {
    error_code ec;
    for (auto [file, command] : {pair{"Makefile", "make"},
                                 {"Cargo.toml", "cargo build"},
                                 {"build.ninja", "ninja"},
                                 {"build/CMakeCache.txt", "cmake --build build"},
                                 {"package.json", "npm run build"},
                                 {"go.mod", "go build ./..."}})
        if (fs::is_regular_file(fs::path(root) / file, ec))
            return command;
    return "";
}

// Keep only the most recent output so errors at the end of a long build
// remain available. Continue draining the pipe even when the log is full.
struct Build {
    string root, log;
    function<bool(const BuildLocation &)> jump;
    GtkWidget *command{}, *run{}, *stop{}, *status{}, *view{}, *locations{};
    int fd = -1;
    GPid child = 0;
    guint timer = 0;
    bool clipped = false;

    void report(const string &s) { gtk_label_set_text(GTK_LABEL(status), s.c_str()); }

    void drain() {
        constexpr size_t limit = 128 * 1024;
        bool changed = false;
        for (int i = 0; i < 32; ++i) {
            char bytes[8192];
            auto n = read(fd, bytes, sizeof bytes);
            if (n <= 0)
                break;
            log.append(bytes, n);
            changed = true;
        }
        if (!changed)
            return;
        if (log.size() > limit) {
            log.erase(0, log.size() - limit);
            clipped = true;
        }
        // GTK's word-wrap cost can dominate the UI for a single huge line.
        // Limit its presentation only. Keep the raw tail for diagnostics.
        string display;
        string_view rest(log);
        while (!rest.empty()) {
            auto end = rest.find('\n');
            auto line = rest.substr(0, end);
            constexpr size_t width = 2048;
            if (line.size() > width)
                display.append(line.substr(0, width)).append("…");
            else
                display.append(line);
            if (end == string_view::npos)
                break;
            display.push_back('\n');
            rest.remove_prefix(end + 1);
        }
        auto text = take(g_utf8_make_valid(display.data(), display.size()));
        auto *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
        gtk_text_buffer_set_text(buffer, text.c_str(), -1);
    }

    void diagnostics() {
        string_view rest(log);
        if (clipped) {
            auto lf = rest.find('\n');
            if (lf == string_view::npos)
                return;
            rest.remove_prefix(lf + 1);
        }
        int count = 0;
        while (!rest.empty() && count < 48) {
            auto lf = rest.find('\n');
            auto row = rest.substr(0, lf);
            if (auto point = build_location(root, row)) {
                auto title =
                    fs::path(point->path).lexically_relative(root).string() + ":" + to_string(point->line);
                if (point->column)
                    title += ":" + to_string(point->column);
                auto *b = add(
                    locations,
                    styled(
                        button(title,
                               [this, target = *point] {
                                   auto fresh =
                                       build_location(root, target.path + ":" + to_string(target.line));
                                   if (!fresh || fresh->path != target.path || !jump(target))
                                       report(
                                           "Check the project file and return to Vim before trying again.");
                               }),
                        "flat"));
                auto *l = GTK_LABEL(gtk_button_get_child(GTK_BUTTON(b)));
                gtk_label_set_xalign(l, 0);
                gtk_label_set_ellipsize(l, PANGO_ELLIPSIZE_MIDDLE);
                ++count;
            }
            if (lf == string_view::npos)
                break;
            rest.remove_prefix(lf + 1);
        }
    }

    void finish(bool cancelled, bool update = true) {
        if (!child)
            return;
        if (timer)
            g_source_remove(timer);
        timer = 0;
        // Signal the process group while its leader is unreaped. A shell may
        // have spawned a compiler or a test runner in the same group.
        kill(-child, SIGKILL);
        int result = 0;
        pid_t waited;
        do {
            waited = waitpid(child, &result, 0);
        } while (waited < 0 && errno == EINTR);
        g_spawn_close_pid(child);
        child = 0;
        if (update) {
            drain();
            string message = cancelled                         ? "Cancelled"
                             : waited > 0 && WIFEXITED(result) ? "Exit " + to_string(WEXITSTATUS(result))
                                                               : "Terminated";
            report(message + (clipped ? " · last 128 KiB shown" : ""));
            gtk_widget_set_sensitive(command, true);
            gtk_widget_set_sensitive(run, true);
            gtk_widget_set_sensitive(stop, false);
            diagnostics();
        }
        close(fd);
        fd = -1;
    }
    ~Build() { finish(true, false); }

    void start() {
        string text = gtk_editable_get_text(GTK_EDITABLE(command));
        if (child)
            return;
        if (!readable(text) || text.find_first_not_of(" ") == string::npos)
            return report("Enter a visible, single-line build command.");
        const char *argv[] = {"/bin/sh", "-c", text.c_str(), nullptr};
        GError *error = nullptr;
        auto ok = g_spawn_async_with_pipes_and_fds(
            root.c_str(), argv, nullptr, GSpawnFlags(G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_CLOEXEC_PIPES),
            [](gpointer) {
                if (setpgid(0, 0) != 0 || dup2(STDOUT_FILENO, STDERR_FILENO) < 0)
                    _exit(125);
            },
            nullptr, -1, -1, -1, nullptr, nullptr, 0, &child, nullptr, &fd, nullptr, &error);
        if (!ok) {
            child = 0;
            report(error ? error->message : "Cannot launch build");
            g_clear_error(&error);
            return;
        }
        if (fcntl(fd, F_SETFL, O_NONBLOCK) < 0) {
            finish(true, false);
            return report("Cannot monitor build output.");
        }
        clear(locations);
        log.clear();
        clipped = false;
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)), "", 0);
        gtk_widget_grab_focus(view);
        gtk_widget_set_sensitive(command, false);
        gtk_widget_set_sensitive(run, false);
        gtk_widget_set_sensitive(stop, true);
        report("Building…");
        timer = g_timeout_add(
            70,
            [](gpointer p) -> gboolean {
                auto *self = static_cast<Build *>(p);
                self->drain();
                siginfo_t info{};
                if (waitid(P_PID, self->child, &info, WEXITED | WNOHANG | WNOWAIT) == 0 &&
                    info.si_pid == self->child) {
                    self->timer = 0;
                    self->finish(false);
                    return G_SOURCE_REMOVE;
                }
                return G_SOURCE_CONTINUE;
            },
            this);
    }
};
} // namespace

optional<BuildLocation> build_location(const string &root, string_view message) {
    auto sep = message.find(':');
    if (!sep || sep == string_view::npos || sep > 900 || !readable(message.substr(0, sep)))
        return nullopt;
    const auto *end = message.data() + message.size();
    int line = 0, column = 0;
    auto [p, err] = from_chars(message.data() + sep + 1, end, line);
    if (err != errc{} || line <= 0 || (p != end && *p != ':'))
        return nullopt;
    if (p != end && p + 1 != end && g_ascii_isdigit(p[1])) {
        auto [next, ec] = from_chars(p + 1, end, column);
        if (ec != errc{} || column <= 0 || (next != end && *next != ':'))
            return nullopt;
    }
    // Build output is untrusted. Only link regular project files. Never treat
    // the rest of the compiler message as a Vim command or path.
    fs::path name(message.substr(0, sep));
    if (root.empty() || !fs::path(root).is_absolute())
        return nullopt;
    error_code ec;
    auto path = fs::canonical(fs::path(root) / name, ec);
    if (ec || !fs::is_regular_file(path, ec) || path.string().size() > 900 || !readable(path.string()))
        return nullopt;
    auto relative = path.lexically_relative(root);
    if (relative.empty() || *relative.begin() == "..")
        return nullopt;
    return BuildLocation{path.string(), line, column};
}

void build_dialog(GtkWindow *parent, const string &root, function<bool(const BuildLocation &)> jump) {
    auto *panel = pad(column(8), 14);
    auto *window = dialog(parent, "Build project", 750, 480, panel);
    gtk_window_set_modal(window, false);
    error_code ec;
    auto path = fs::canonical(root, ec);
    if (ec || !readable(path.string()) || !fs::is_directory(path, ec)) {
        add(panel, label("A local project directory is required."));
        gtk_window_present(window);
        return;
    }
    auto *b = new Build;
    g_object_set_data_full(G_OBJECT(panel), "build", b,
                           [](gpointer data) { delete static_cast<Build *>(data); });
    b->root = path.string();
    b->jump = std::move(jump);
    auto *dir = add(panel, label(b->root));
    gtk_label_set_ellipsize(GTK_LABEL(dir), PANGO_ELLIPSIZE_NONE);
    gtk_label_set_wrap(GTK_LABEL(dir), true);
    gtk_label_set_wrap_mode(GTK_LABEL(dir), PANGO_WRAP_CHAR);
    add(panel, label("Runs locally with /bin/sh. Review the command and trust this project before running.",
                     "dim-label"));
    auto *actions = add(panel, row());
    b->command = add(actions, expand(gtk_entry_new()));
    gtk_entry_set_placeholder_text(GTK_ENTRY(b->command), "Build command");
    gtk_entry_set_max_length(GTK_ENTRY(b->command), 4096);
    gtk_editable_set_text(GTK_EDITABLE(b->command), suggestion(b->root).c_str());
    b->run = add(actions, button("Run build", [b] { b->start(); }));
    gtk_widget_set_tooltip_text(b->run, "Run the displayed build command (F5)");
    // Scope F5 to this dialog: the local command must be visible for review.
    auto *keys = gtk_event_controller_key_new();
    g_signal_connect_object(keys, "key-pressed",
                            G_CALLBACK(+[](GtkEventControllerKey *, guint key, guint, GdkModifierType state,
                                           GtkWidget *run) -> gboolean {
                                if (key != GDK_KEY_F5 || (state & gtk_accelerator_get_default_mod_mask()))
                                    return false;
                                if (gtk_widget_get_mapped(run) && gtk_widget_is_sensitive(run))
                                    g_signal_emit_by_name(run, "clicked");
                                return true;
                            }),
                            b->run, G_CONNECT_DEFAULT);
    gtk_widget_add_controller(GTK_WIDGET(window), keys);
    b->stop = add(actions, button("Cancel", [b] { b->finish(true); }));
    gtk_widget_set_sensitive(b->stop, false);
    b->status = add(panel, label("Closing this window cancels the active build."));
    b->view = gtk_text_view_new();
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(b->view), true);
    gtk_text_view_set_editable(GTK_TEXT_VIEW(b->view), false);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(b->view), GTK_WRAP_WORD_CHAR);
    auto *output = add(panel, scroll(b->view));
    auto *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(output));
    g_signal_connect(adj, "changed", G_CALLBACK(+[](GtkAdjustment *adjustment, gpointer) {
                         gtk_adjustment_set_value(adjustment, gtk_adjustment_get_upper(adjustment));
                     }),
                     nullptr);
    add(panel, label("Diagnostics · select a project location to open it in Vim", "dim-label"));
    b->locations = column(1);
    auto *links = add(panel, scroll(b->locations));
    gtk_widget_set_vexpand(links, false);
    gtk_widget_set_size_request(links, -1, 104);
    gtk_window_present(window);
}
} // namespace temper
