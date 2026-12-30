#include "ide.hpp"
#include "ide_build.hpp"
#include "ui.hpp"
#include "vim_view.hpp"
#include <algorithm>
#include <fcntl.h>
#include <filesystem>
#include <optional>
#include <sys/stat.h>
#include <unistd.h>

namespace temper {
namespace {
namespace fs = std::filesystem;
using namespace std;
using namespace ui;

// Don't deliver Vim keystrokes to an external foreground job (:shell, :!, etc.).
bool vim_foreground(Terminal &term) {
    if (!term.alive())
        return false;
    auto *pty = vte_terminal_get_pty(term.vte);
    auto pid = pty ? tcgetpgrp(vte_pty_get_fd(pty)) : -1;
    if (pid <= 0)
        return false;
    error_code ec;
    auto name = fs::read_symlink("/proc/" + to_string(pid) + "/exe", ec).filename().string();
    return !ec && (name == "vim" || name.starts_with("vim.") || name == "vim9");
}

bool run_ex(Terminal &term, const string &command) {
    if (!vim_foreground(term))
        return false;
    // CTRL-\ CTRL-N exits Insert, Visual, command-line or terminal-job mode.
    string keys = "\034\016:" + command + "\r";
    vte_terminal_feed_child(term.vte, keys.data(), keys.size());
    gtk_widget_grab_focus(term.widget());
    return true;
}

struct Match {
    string path;
    int line = 0;
    string snippet;
};

string edit_command(const Match &file) {
    // Never interpolate a filename as Ex syntax. Encode the bytes as a Vim
    // string, then let Vim escape the resulting name for :edit.
    static constexpr char hex[] = "0123456789abcdef";
    string bytes;
    for (unsigned char c : file.path) {
        bytes += "\\x";
        bytes += hex[c >> 4];
        bytes += hex[c & 15];
    }
    return "execute 'hide edit " + (file.line ? "+" + to_string(file.line) + " " : string()) +
           "' . fnameescape(\"" + bytes + "\")";
}

bool safe_name(const string &s) {
    if (!g_utf8_validate(s.data(), s.size(), nullptr) || s.size() > 900)
        return false;
    for (auto *p = s.c_str(); *p; p = g_utf8_next_char(p)) {
        auto c = g_utf8_get_char(p);
        if (g_unichar_iscntrl(c) || g_unichar_type(c) == G_UNICODE_FORMAT)
            return false;
    }
    return true;
}

bool fuzzy(const string &name, const string &query) {
    auto path = take(g_utf8_casefold(name.c_str(), -1));
    auto want = take(g_utf8_casefold(query.c_str(), -1));
    auto *p = path.c_str();
    for (auto *q = want.c_str(); *q; q = g_utf8_next_char(q)) {
        auto c = g_utf8_get_char(q);
        while (*p && g_utf8_get_char(p) != c)
            p = g_utf8_next_char(p);
        if (!*p)
            return false;
        p = g_utf8_next_char(p);
    }
    return true;
}

struct Results {
    vector<Match> items;
    bool capped = false;
};

// Only explicit project searches read file contents. Bound bytes and entries,
// skip links, and avoid opening special files even if names change on disk.
Results scan(const string &root, const string &needle, GCancellable *stop) {
    Results result;
    size_t visited = 0, bytes = 0;
    error_code ec;
    fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
    for (; !ec && it != fs::recursive_directory_iterator{}; it.increment(ec)) {
        if (g_cancellable_is_cancelled(stop))
            return {};
        if (++visited > 12000 || bytes >= 64 * 1024 * 1024 || result.items.size() >= 6000) {
            result.capped = true;
            break;
        }
        auto path = it->path();
        auto name = path.filename().string();
        if (name.starts_with('.') || name == "node_modules" || name == "target" || name == "build" ||
            it.depth() > 20 || !safe_name(path.string())) {
            it.disable_recursion_pending();
            continue;
        }
        error_code error;
        if (!fs::is_regular_file(it->symlink_status(error)))
            continue;
        if (needle.empty()) {
            result.items.push_back({path.string(), 0, {}});
            continue;
        }
        constexpr size_t limit = 256 * 1024;
        int fd = open(path.c_str(), O_PATH | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0)
            continue;
        struct stat st{};
        if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 1 || st.st_size > off_t(limit)) {
            close(fd);
            continue;
        }
        int pinned = fd;
        fd = open(("/proc/self/fd/" + to_string(pinned)).c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
        close(pinned);
        if (fd < 0)
            continue;
        string data(st.st_size, 0);
        ssize_t count = read(fd, data.data(), data.size());
        close(fd);
        if (count <= 0)
            continue;
        data.resize(count);
        bytes += count;
        if (!g_utf8_validate(data.data(), data.size(), nullptr))
            continue;
        size_t pos = 0;
        int line = 1;
        while (pos < data.size()) {
            auto next = data.find('\n', pos);
            auto row = string_view(data).substr(pos, next - pos);
            if (row.find(needle) != string_view::npos) {
                auto snippet = take(g_utf8_make_valid(row.data(), min<size_t>(160, row.size())));
                result.items.push_back({path.string(), line, std::move(snippet)});
                if (result.items.size() >= 500) {
                    result.capped = true;
                    return result;
                }
            }
            if (next == string::npos)
                break;
            pos = next + 1;
            ++line;
        }
    }
    std::sort(result.items.begin(), result.items.end(),
              [](const Match &a, const Match &b) { return tie(a.path, a.line) < tie(b.path, b.line); });
    return result;
}

struct Picker : enable_shared_from_this<Picker> {
    weak_ptr<Terminal> term;
    string root;
    GtkWindow *dialog{};
    GtkWidget *list{}, *filter{}, *note{};
    Results files;
    optional<Match> selected;
    bool searching = false;
    GCancellable *cancel{};
    ~Picker() {
        if (cancel) {
            g_cancellable_cancel(cancel);
            g_object_unref(cancel);
        }
    }
    void open(const Match &file) {
        auto t = term.lock();
        if (!t || !run_ex(*t, edit_command(file))) {
            gtk_label_set_text(GTK_LABEL(note), "Return to Vim before opening a file.");
            return;
        }
        gtk_window_destroy(dialog);
    }
    void render() {
        clear(list);
        selected.reset();
        string query = gtk_editable_get_text(GTK_EDITABLE(filter));
        int count = 0;
        for (auto &file : files.items) {
            auto path = fs::path(file.path).lexically_relative(root).string();
            if (!searching && !query.empty() && !fuzzy(path, query))
                continue;
            if (count++ >= 90)
                continue;
            if (!selected)
                selected = file;
            if (file.line)
                path += ":" + to_string(file.line) + "    " + file.snippet;
            auto *b = add(list, styled(button(path, [this, file] { open(file); }), "flat"));
            auto *l = GTK_LABEL(gtk_button_get_child(GTK_BUTTON(b)));
            gtk_label_set_xalign(l, 0);
            gtk_label_set_ellipsize(l, PANGO_ELLIPSIZE_END);
        }
        string msg = to_string(min(count, 90)) + " of " + to_string(count) +
                     (files.capped ? "+   ·   Search limit reached" : " matches");
        gtk_label_set_text(GTK_LABEL(note), msg.c_str());
    }
    void refresh() {
        if (cancel) {
            g_cancellable_cancel(cancel);
            g_object_unref(cancel);
        }
        cancel = g_cancellable_new();
        selected.reset();
        clear(list);
        string text = searching ? gtk_editable_get_text(GTK_EDITABLE(filter)) : "";
        if (searching && text.empty()) {
            gtk_label_set_text(GTK_LABEL(note), "Enter literal text to search the project.");
            return;
        }
        gtk_label_set_text(GTK_LABEL(note), "Reading project…");
        struct Work {
            weak_ptr<Picker> picker;
            string root, text;
        };
        auto *task = g_task_new(
            nullptr, cancel,
            [](GObject *, GAsyncResult *res, gpointer) {
                auto *task = G_TASK(res);
                auto *work = static_cast<Work *>(g_task_get_task_data(task));
                auto self = work->picker.lock();
                if (!self || self->cancel != g_task_get_cancellable(task))
                    return;
                unique_ptr<Results> data(static_cast<Results *>(g_task_propagate_pointer(task, nullptr)));
                if (data) {
                    self->files = std::move(*data);
                    self->render();
                }
            },
            nullptr);
        g_task_set_task_data(task, new Work{weak_from_this(), root, text},
                             [](gpointer p) { delete static_cast<Work *>(p); });
        g_task_run_in_thread(task, [](GTask *t, gpointer, gpointer p, GCancellable *c) {
            auto *work = static_cast<Work *>(p);
            auto *data = new Results(scan(work->root, work->text, c));
            g_task_return_pointer(t, data, [](gpointer q) { delete static_cast<Results *>(q); });
        });
        g_object_unref(task);
    }
};

void project(shared_ptr<Terminal> term, GtkWindow *parent, bool text) {
    auto state = make_shared<Picker>();
    state->root = term->cwd();
    state->term = term;
    state->searching = text;
    auto *panel = pad(column(), 14);
    state->dialog = dialog(parent, text ? "Search project" : "Quick open", 560, 550, panel);
    add(panel, label(state->root, "dim-label"));
    auto *row = add(panel, ui::row());
    state->filter = add(row, expand(gtk_entry_new()));
    gtk_entry_set_placeholder_text(GTK_ENTRY(state->filter),
                                   text ? "Search text, then Enter" : "Filter project files");
    gtk_entry_set_max_length(GTK_ENTRY(state->filter), 256);
    connect(state->filter, "activate", [state] {
        if (state->searching)
            state->refresh();
        else if (state->selected)
            state->open(*state->selected);
    });
    if (!text)
        connect(state->filter, "changed", [state] { state->render(); });
    add(row, button(text ? "Search" : "Refresh", [state] { state->refresh(); }));
    state->note = add(panel, label(""));
    state->list = column(1);
    add(panel, scroll(state->list));
    state->refresh();
    gtk_window_present(state->dialog);
    gtk_widget_grab_focus(state->filter);
}
} // namespace

GtkWidget *ide_toolbar(shared_ptr<Terminal> term, GtkWindow *parent, function<void()> changes) {
    auto *bar = row(2);
    auto *status = add(bar, expand(label("Vim 9", "dim-label")));
    auto *scroller = add(bar, expand(gtk_scrolled_window_new()));
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
    gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(scroller), true);
    auto *controls = row(1);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroller), controls);
    add(controls, vim_render_switch(term->vte));
    add(controls, vim_language_menu(term, parent, status));
    add(controls, button("Git", std::move(changes), "Review working tree and staged changes"));
    add(controls,
        icon("folder-open-symbolic", "Quick open in Vim", [term, parent] { project(term, parent, false); }));
    add(controls,
        icon("system-search-symbolic", "Search project", [term, parent] { project(term, parent, true); }));
    auto action = [&](const char *icon_name, const char *tip, const char *command) {
        add(controls, icon(icon_name, tip, [term, command, status] {
                if (!run_ex(*term, command))
                    gtk_label_set_text(GTK_LABEL(status), "Vim unavailable");
            }));
    };
    action("sidebar-show-symbolic", "Toggle project explorer (Vim netrw)", "Lexplore");
    action("document-save-symbolic", "Save current buffer", "write");
    action("document-save-as-symbolic", "Save all buffers", "wall");
    add(controls, button("Build…", [term, parent] {
            build_dialog(parent, term->cwd(), [weak = weak_ptr<Terminal>(term)](const BuildLocation &point) {
                auto t = weak.lock();
                auto command = edit_command({point.path, point.line, {}});
                if (point.column)
                    command +=
                        " | call cursor(" + to_string(point.line) + "," + to_string(point.column) + ")";
                return t && run_ex(*t, command);
            });
        }));
    action("view-dual-symbolic", "Vertical split", "vsplit");
    action("view-more-horizontal-symbolic", "Horizontal split", "split");
    action("go-previous-symbolic", "Previous buffer", "hide bprevious");
    action("go-next-symbolic", "Next buffer", "hide bnext");
    action("go-up-symbolic", "Previous quickfix diagnostic", "cprevious");
    action("go-down-symbolic", "Next quickfix diagnostic", "cnext");
    action("view-list-symbolic", "Open quickfix", "copen");
    g_signal_connect_object(term->vte, "cursor-moved", G_CALLBACK(+[](VteTerminal *vte, GtkWidget *w) {
                                long col = 0;
                                long line = 0;
                                vte_terminal_get_cursor_position(vte, &col, &line);
                                string title = "Vim 9  ·  " + to_string(line + 1) + ":" + to_string(col + 1);
                                gtk_label_set_text(GTK_LABEL(w), title.c_str());
                                gtk_widget_set_tooltip_text(w, "Cursor position in terminal cells");
                            }),
                            status, G_CONNECT_DEFAULT);
    return bar;
}
} // namespace temper
