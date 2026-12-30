#include "notebook.hpp"
#include "ui.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <fcntl.h>
#include <sstream>
#include <stdexcept>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace temper {
namespace {
using namespace ui;
using std::string;
constexpr size_t max_file = 1 << 20, max_cell = 256 << 10, max_output = 256 << 10;

bool safe_char(gunichar c) {
    return c == '\t' || c == '\n' ||
           (!g_unichar_iscntrl(c) && g_unichar_type(c) != G_UNICODE_FORMAT && c != 0x2028 && c != 0x2029 &&
            c != 0x2800);
}

bool runnable(const NotebookSegment &s) {
    if (s.text.empty())
        return false;
    for (auto p = s.text.c_str(); *p; p = g_utf8_next_char(p)) {
        if (!safe_char(g_utf8_get_char(p)))
            return false;
    }
    for (auto name : {"", "bash", "sh", "shell", "fish", "zsh", "pwsh", "powershell"})
        if (s.language == name)
            return true;
    return false;
}

string read_file(const string &file) {
    if (!file.ends_with(".jtnb.md"))
        throw std::runtime_error("Expected a .jtnb.md file");
    int fd = open(file.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    struct stat st{};
    if (fd < 0 || fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size > off_t(max_file)) {
        if (fd >= 0)
            close(fd);
        throw std::runtime_error("Choose a regular local file of at most 1 MiB");
    }
    string contents(max_file + 1, 0);
    size_t used = 0;
    while (used < contents.size()) {
        auto n = read(fd, contents.data() + used, contents.size() - used);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0) {
            close(fd);
            throw std::runtime_error("Cannot read notebook");
        }
        if (!n)
            break;
        used += size_t(n);
    }
    close(fd);
    contents.resize(used);
    return contents;
}

GtkWidget *text_box(const string &text) {
    auto *w = gtk_text_view_new();
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(w), true);
    gtk_text_view_set_editable(GTK_TEXT_VIEW(w), false);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(w), false);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(w), GTK_WRAP_WORD_CHAR);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(w)), text.c_str(), -1);
    auto *box = scroll(w);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(box), 240);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(box), true);
    gtk_widget_set_vexpand(box, false);
    gtk_widget_set_size_request(box, -1, 44);
    return box;
}

struct Cell {
    string script, cwd, interpreter;
    GtkWidget *status{}, *run{}, *stop{};
    std::array<GtkWidget *, 2> views{};
    std::array<int, 2> pipes{-1, -1};
    size_t retained = 0;
    bool clipped = false;
    GPid child = 0;
    guint timer = 0;
    static inline int running = 0;

    void report(const string &value) { gtk_label_set_text(GTK_LABEL(status), value.c_str()); }

    void drain(size_t index) {
        int fd = pipes[index];
        if (fd < 0)
            return;
        char bytes[8192];
        for (int i = 0; i < 16; ++i) {
            auto n = read(fd, bytes, sizeof bytes);
            if (n <= 0)
                break;
            auto keep = std::min(size_t(n), max_output - retained);
            if (keep < size_t(n))
                clipped = true;
            if (keep == 0)
                continue;
            retained += keep;
            auto text = take(g_utf8_make_valid(bytes, keep));
            auto *view = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(views[index]));
            auto *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
            gtk_text_buffer_insert_at_cursor(buffer, text.c_str(), -1);
        }
    }

    // The leader remains unreaped until after signalling its process group.
    // It cannot be recycled as an unrelated process ID during cleanup.
    void finish(bool cancelled, bool update = true) {
        if (!child)
            return;
        if (timer)
            g_source_remove(timer);
        timer = 0;
        kill(-child, SIGKILL);
        int result = 0;
        pid_t waited;
        do {
            waited = waitpid(child, &result, 0);
        } while (waited < 0 && errno == EINTR);
        g_spawn_close_pid(child);
        child = 0;
        --running;
        if (update) {
            drain(0);
            drain(1);
            string message = cancelled                         ? "Stopped"
                             : waited > 0 && WIFEXITED(result) ? "Exit " + std::to_string(WEXITSTATUS(result))
                                                               : "Terminated";
            report(message + (clipped ? " · output truncated" : ""));
            gtk_widget_set_sensitive(run, true);
            gtk_widget_set_sensitive(stop, false);
        }
        for (int &fd : pipes) {
            if (fd >= 0)
                close(fd);
            fd = -1;
        }
    }
    ~Cell() { finish(true, false); }

    bool poll() {
        drain(0);
        drain(1);
        siginfo_t info{};
        if (waitid(P_PID, child, &info, WEXITED | WNOHANG | WNOWAIT) == 0 && info.si_pid == child) {
            timer = 0;
            finish(false);
            return false;
        }
        return true;
    }
    void start() {
        if (child)
            return;
        if (running >= 8)
            return report("Eight cells are already running");
        // Use an anonymous file, never interpolate notebook text into argv.
        int fd = memfd_create("temper-cell", MFD_CLOEXEC);
        if (fd < 0 || write(fd, script.data(), script.size()) != ssize_t(script.size()) ||
            lseek(fd, 0, SEEK_SET) != 0) {
            if (fd >= 0)
                close(fd);
            return report("Cannot prepare source");
        }
        std::vector<const char *> args = {interpreter.c_str()};
        if (interpreter == "pwsh" || interpreter == "powershell")
            args.insert(args.end(), {"-NoLogo", "-NonInteractive", "-Command", "-"});
        args.push_back(nullptr);
        GError *error = nullptr;
        auto ok = g_spawn_async_with_pipes_and_fds(
            cwd.c_str(), args.data(), nullptr,
            GSpawnFlags(G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_CLOEXEC_PIPES),
            [](gpointer) {
                if (setpgid(0, 0) != 0)
                    _exit(125);
            },
            nullptr, fd, -1, -1, nullptr, nullptr, 0, &child, nullptr, &pipes[0], &pipes[1], &error);
        close(fd);
        if (!ok) {
            child = 0;
            report(error ? error->message : "Cannot start interpreter");
            g_clear_error(&error);
            return;
        }
        ++running;
        retained = 0;
        clipped = false;
        for (size_t i = 0; i < 2; ++i) {
            if (fcntl(pipes[i], F_SETFL, O_NONBLOCK) < 0) {
                finish(true, false);
                return report("Cannot monitor output");
            }
            auto *view = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(views[i]));
            gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)), "", 0);
            visible(views[i], true);
        }
        report("Running");
        gtk_widget_set_sensitive(run, false);
        gtk_widget_set_sensitive(stop, true);
        timer =
            g_timeout_add(40, [](gpointer p) -> gboolean { return static_cast<Cell *>(p)->poll(); }, this);
    }
};

void show_segment(GtkWidget *list, const NotebookSegment &s, const string &cwd, const string &shell) {
    if (!s.code) {
        auto *title = add(list, label(s.text));
        gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_NONE);
        gtk_label_set_wrap(GTK_LABEL(title), true);
        gtk_label_set_wrap_mode(GTK_LABEL(title), PANGO_WRAP_WORD_CHAR);
        gtk_label_set_selectable(GTK_LABEL(title), true);
        return;
    }
    auto *box = add(list, styled(column(6), "card"));
    auto *head = add(box, row());
    auto interpreter = (s.language.empty() || s.language == "shell") ? shell : s.language;
    add(head, expand(label(interpreter)));
    add(head, button("Copy", [box, text = s.text] { copy(box, text); }));
    add(box, text_box(s.text));
    if (!s.runnable) {
        add(head, label("Display only"));
        return;
    }
    auto *c = new Cell{s.text, cwd, interpreter};
    g_object_set_data_full(G_OBJECT(box), "cell", c, [](gpointer p) { delete static_cast<Cell *>(p); });
    c->status = add(head, label("Ready"));
    c->run = add(head, button("Run cell", [c] { c->start(); }));
    c->stop = add(head, button("Stop", [c] { c->finish(true); }));
    gtk_widget_set_sensitive(c->stop, false);
    auto *outputs = add(box, row());
    gtk_box_set_homogeneous(GTK_BOX(outputs), true);
    for (size_t i = 0; i < 2; ++i) {
        auto *side = add(outputs, column(3));
        add(side, label(i ? "stderr" : "stdout", "muted"));
        c->views[i] = add(side, text_box(""));
        visible(c->views[i], false);
    }
}
} // namespace

std::vector<NotebookSegment> parse_notebook(const std::string &markdown) {
    if (markdown.size() > max_file || !g_utf8_validate(markdown.data(), markdown.size(), nullptr))
        throw std::runtime_error("Expected UTF-8 up to 1 MiB");
    std::vector<NotebookSegment> result;
    std::istringstream input(markdown);
    NotebookSegment pending;
    std::string line;
    size_t cells = 0, fence = 0;
    auto emit = [&] {
        if (pending.code || !pending.text.empty())
            result.push_back(std::move(pending));
        pending = {};
    };
    while (std::getline(input, line)) {
        if (line.ends_with('\r'))
            line.pop_back();
        auto first = line.find_first_not_of(' ');
        auto count = first <= 3 ? line.find_first_not_of('`', first) : std::string::npos;
        auto n = first <= 3 ? (count == std::string::npos ? line.size() : count) - first : 0;
        if (!pending.code && n >= 3) {
            emit();
            if (++cells > 128)
                throw std::runtime_error("Notebook exceeds 128 cells");
            pending.code = true;
            fence = n;
            std::istringstream info(line.substr(first + n));
            info >> pending.language;
            for (char &c : pending.language)
                c = g_ascii_tolower(c);
        } else if (pending.code && n >= fence &&
                   line.find_first_not_of(" \t", first + n) == std::string::npos) {
            pending.runnable = runnable(pending);
            emit();
        } else {
            pending.text += line + '\n';
            if (pending.text.size() > max_cell)
                throw std::runtime_error("Segment exceeds 256 KiB");
        }
    }
    // An unterminated fence is never executable.
    emit();
    return result;
}

void notebook(GtkWindow *parent, std::string cwd, std::string file, std::string shell) {
    using namespace ui;
    if (file.empty()) {
        auto *chooser = gtk_file_dialog_new();
        gtk_file_dialog_set_title(chooser, "Open notebook");
        auto *filter = gtk_file_filter_new();
        gtk_file_filter_add_pattern(filter, "*.jtnb.md");
        auto *filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
        g_list_store_append(filters, filter);
        gtk_file_dialog_set_filters(chooser, G_LIST_MODEL(filters));
        g_object_unref(filter);
        g_object_unref(filters);
        auto *dir = g_file_new_for_path(cwd.c_str());
        gtk_file_dialog_set_initial_folder(chooser, dir);
        g_object_unref(dir);
        struct Request {
            std::string cwd, shell;
            GWeakRef parent{};
        };
        auto *req = new Request{cwd, shell};
        g_weak_ref_init(&req->parent, parent);
        gtk_file_dialog_open(
            chooser, parent, nullptr,
            [](GObject *d, GAsyncResult *result, gpointer data) {
                auto *request = static_cast<Request *>(data);
                auto *parent = static_cast<GtkWindow *>(g_weak_ref_get(&request->parent));
                if (auto *f = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(d), result, nullptr)) {
                    auto path = take(g_file_get_path(f));
                    g_object_unref(f);
                    if (parent && gtk_widget_get_mapped(GTK_WIDGET(parent)) && !path.empty())
                        notebook(parent, request->cwd, path, request->shell);
                }
                if (parent)
                    g_object_unref(parent);
                g_weak_ref_clear(&request->parent);
                delete request;
            },
            req);
        g_object_unref(chooser);
        return;
    }
    auto *list = pad(column(12), 18);
    auto *d = dialog(parent, "Temper · Notebook", 760, 640, scroll(list));
    add(list, label("Review each cell before running it. Commands run locally in " + cwd, "caption"));
    try {
        auto items = parse_notebook(read_file(file));
        if (items.empty())
            add(list, label("Empty notebook"));
        for (auto &item : items)
            show_segment(list, item, cwd, shell);
    } catch (const std::exception &e) {
        add(list, label(e.what(), "bad"));
    }
    gtk_window_present(d);
}
} // namespace temper
