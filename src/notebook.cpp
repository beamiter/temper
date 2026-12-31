#include "notebook.hpp"
#include "ui.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <fcntl.h>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string_view>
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
        // Review must also catch invisible spaces, fillers and variation selectors
        // that Unicode does not classify as format controls.
        auto c = g_utf8_get_char(p);
        if (!safe_char(c) || (c > 0x7f && g_unichar_isspace(c)) || c == 0x034f ||
            (c >= 0x115f && c <= 0x1160) || (c >= 0x17b4 && c <= 0x17b5) || (c >= 0x180b && c <= 0x180f) ||
            (c >= 0x2060 && c <= 0x206f) || c == 0x3164 || (c >= 0xfe00 && c <= 0xfe0f) || c == 0xffa0 ||
            (c >= 0xfff0 && c <= 0xfff8) || (c >= 0xe0000 && c <= 0xe0fff))
            return false;
    }
    for (auto name : {"", "bash", "sh", "shell", "fish", "zsh", "pwsh", "powershell"})
        if (s.language == name)
            return true;
    return false;
}

// Match the first whitespace-delimited language token, without treating any
// remaining notebook metadata as interpreter arguments.
std::string_view first_word(std::string_view info) {
    auto space = [](const char *p) {
        auto c = g_utf8_get_char(p);
        return g_unichar_isspace(c) || c == '\v' || c == 0x85;
    };
    auto start = info.data(), end = start + info.size();
    while (start != end && space(start))
        start = g_utf8_next_char(start);
    auto p = start;
    while (p != end && !space(p))
        p = g_utf8_next_char(p);
    return info.substr(start - info.data(), p - start);
}

string read_file(const string &file) {
    if (!is_notebook_path(file))
        throw std::runtime_error("Expected a .jtnb.md file");
    if (!g_path_is_absolute(file.c_str()) || !g_utf8_validate(file.data(), file.size(), nullptr))
        throw std::runtime_error("Choose a local notebook with a UTF-8 path");
    for (auto p = file.c_str(); *p; p = g_utf8_next_char(p)) {
        if (*p == '\n' || *p == '\t' || !safe_char(g_utf8_get_char(p)))
            throw std::runtime_error("The notebook path contains hidden or control characters");
    }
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

// Keep only a prefix that could still form a valid UTF-8 character. A malformed
// sequence (including an embedded NUL) must not swallow the text following it.
string decode_output(string &tail, std::string_view bytes) {
    tail.append(bytes);
    string text;
    std::string_view rest(tail);
    while (!rest.empty()) {
        const char *bad;
        g_utf8_validate(rest.data(), rest.size(), &bad);
        auto valid = size_t(bad - rest.data());
        text.append(rest.data(), valid);
        rest.remove_prefix(valid);
        if (rest.empty())
            break;
        unsigned char lead = rest[0];
        size_t used = 1;
        if (lead >= 0xc2 && lead <= 0xf4) {
            // Exclude overlong encodings, surrogates and values above U+10FFFF.
            int lo = lead == 0xe0 ? 0xa0 : lead == 0xf0 ? 0x90 : 0x80;
            int hi = lead == 0xed ? 0x9f : lead == 0xf4 ? 0x8f : 0xbf;
            while (used < rest.size() && used < size_t(g_utf8_skip[lead])) {
                unsigned char c = rest[used];
                if (c < lo || c > hi)
                    break;
                ++used;
                lo = 0x80;
                hi = 0xbf;
            }
            if (used == rest.size() && used < size_t(g_utf8_skip[lead]))
                break;
        }
        text += "�";
        rest.remove_prefix(used);
    }
    tail.erase(0, tail.size() - rest.size());
    return text;
}

void append_output(GtkWidget *box, const string &text) {
    if (text.empty())
        return;
    auto *view = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(box));
    auto *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
    GtkTextIter end;
    gtk_text_buffer_get_end_iter(buffer, &end);
    // If the selection ends at the append point, preserve its original extent.
    GtkTextMark *edge = nullptr;
    int offset = 0;
    if (gtk_text_buffer_get_has_selection(buffer)) {
        for (auto *mark : {gtk_text_buffer_get_insert(buffer), gtk_text_buffer_get_selection_bound(buffer)}) {
            GtkTextIter pos;
            gtk_text_buffer_get_iter_at_mark(buffer, &pos, mark);
            if (gtk_text_iter_is_end(&pos)) {
                edge = mark;
                offset = gtk_text_iter_get_offset(&pos);
                break;
            }
        }
    }
    gtk_text_buffer_insert(buffer, &end, text.data(), text.size());
    if (edge) {
        gtk_text_buffer_get_iter_at_offset(buffer, &end, offset);
        gtk_text_buffer_move_mark(buffer, edge, &end);
    }
}

struct Cell {
    string script, cwd, interpreter;
    GtkWidget *status{}, *run{}, *stop{};
    std::array<GtkWidget *, 2> views{};
    std::array<int, 2> pipes{-1, -1};
    std::array<string, 2> tails{};
    size_t retained = 0;
    bool clipped = false;
    GPid child = 0;
    guint timer = 0;
    static inline int running = 0;
    std::function<void(bool, bool)> on_finish{};

    void report(const string &value) { gtk_label_set_text(GTK_LABEL(status), value.c_str()); }

    void flush(size_t index) {
        if (!tails[index].empty()) {
            append_output(views[index], "�");
            tails[index].clear();
        }
    }

    void drain(size_t index) {
        int fd = pipes[index];
        if (fd < 0)
            return;
        char bytes[8192];
        for (int i = 0; i < 16; ++i) {
            auto n = read(fd, bytes, sizeof bytes);
            if (!n)
                flush(index);
            if (n <= 0)
                break;
            auto keep = std::min(size_t(n), max_output - retained);
            if (keep < size_t(n))
                clipped = true;
            if (keep == 0)
                continue;
            retained += keep;
            append_output(views[index], decode_output(tails[index], {bytes, keep}));
            if (retained == max_output) {
                flush(0);
                flush(1);
            }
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
            flush(0);
            flush(1);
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
        if (update && on_finish)
            on_finish(!cancelled && waited > 0 && WIFEXITED(result) && WEXITSTATUS(result) == 0, cancelled);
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
        tails = {};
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

Cell *show_segment(GtkWidget *list, const NotebookSegment &s, const string &cwd, const string &shell) {
    if (!s.code) {
        auto *title = add(list, label(s.text));
        gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_NONE);
        gtk_label_set_wrap(GTK_LABEL(title), true);
        gtk_label_set_wrap_mode(GTK_LABEL(title), PANGO_WRAP_WORD_CHAR);
        gtk_label_set_selectable(GTK_LABEL(title), true);
        return nullptr;
    }
    auto *box = add(list, styled(column(6), "card"));
    auto *head = add(box, row());
    auto interpreter = (s.language.empty() || s.language == "shell") ? shell : s.language;
    add(head, expand(label(interpreter)));
    add(head, button("Copy", [box, text = s.text] { copy(box, text); }));
    add(box, text_box(s.text));
    if (!s.runnable) {
        add(head, label("Display only"));
        return nullptr;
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
    return c;
}

// A batch references only the frozen cells shown for review. No re-read of
// the file or inference of the next command from output takes place.
struct Batch : std::enable_shared_from_this<Batch> {
    std::vector<Cell *> cells;
    GtkWidget *run{}, *status{};
    bool active = false, stop_on_failure = false;
    size_t index = 0, failures = 0;

    void report(const string &message) { gtk_label_set_text(GTK_LABEL(status), message.c_str()); }

    void busy(bool value) {
        active = value;
        gtk_widget_set_sensitive(run, !active);
        for (auto *c : cells)
            gtk_widget_set_sensitive(c->run, !active && !c->child);
    }

    void stop_all() {
        active = false;
        for (auto *c : cells)
            c->finish(true);
        busy(false);
        report("Stopped");
    }

    void next() {
        while (index < cells.size()) {
            auto *c = cells[index];
            report("Cell " + std::to_string(index + 1) + " of " + std::to_string(cells.size()));
            c->start();
            if (c->child)
                return;
            ++failures;
            if (stop_on_failure) {
                busy(false);
                return report("Could not start cell " + std::to_string(index + 1));
            }
            ++index;
        }
        busy(false);
        report(failures ? "Finished · " + std::to_string(failures) + " failed" : "All cells completed");
    }

    void finished(Cell *c, bool ok, bool cancelled) {
        if (!active || cells[index] != c)
            return;
        if (cancelled || (!ok && stop_on_failure)) {
            busy(false);
            return report(string(cancelled ? "Stopped at cell " : "Failed at cell ") +
                          std::to_string(index + 1));
        }
        if (!ok)
            ++failures;
        // Cell::finish re-enables its individual Run button.
        gtk_widget_set_sensitive(c->run, false);
        ++index;
        next();
    }

    bool idle() const {
        return !active && !cells.empty() &&
               std::none_of(cells.begin(), cells.end(), [](Cell *c) { return c->child != 0; });
    }

    void review(GtkWindow *parent) {
        if (!idle())
            return report("Wait for running cells or stop them first");
        auto *body = pad(column(10), 18);
        auto *confirm = dialog(parent, "Review notebook commands", 680, 560, body);
        add(body, label("Cells run in order. By default, later cells still run if a command fails."));
        auto *list = column(10);
        add(body, scroll(list));
        add(list, label("Working directory", "caption"));
        add(list, text_box(cells.front()->cwd));
        size_t number = 0;
        for (auto *c : cells) {
            auto *title = add(list, label("Cell " + std::to_string(++number) + " · " + c->interpreter));
            gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_NONE);
            gtk_label_set_wrap(GTK_LABEL(title), true);
            gtk_label_set_wrap_mode(GTK_LABEL(title), PANGO_WRAP_WORD_CHAR);
            add(list, text_box(c->script));
        }
        auto *stop = add(body, gtk_check_button_new_with_label("Stop on first failure"));
        auto *actions = add(body, row());
        gtk_widget_set_halign(actions, GTK_ALIGN_END);
        auto *cancel = add(actions, button("Cancel", [confirm] { gtk_window_destroy(confirm); }));
        add(actions, styled(button("Run reviewed cells",
                                   [weak = weak_from_this(), confirm, stop] {
                                       bool halt = gtk_check_button_get_active(GTK_CHECK_BUTTON(stop));
                                       gtk_window_destroy(confirm);
                                       auto batch = weak.lock();
                                       if (!batch || !batch->idle())
                                           return;
                                       batch->busy(true);
                                       batch->stop_on_failure = halt;
                                       batch->index = batch->failures = 0;
                                       batch->next();
                                   }),
                            "suggested-action"));
        gtk_window_set_focus(confirm, cancel);
        gtk_window_present(confirm);
    }
};
} // namespace

bool is_notebook_path(const std::string &path) {
    constexpr std::string_view suffix = ".jtnb.md";
    return path.size() >= suffix.size() && path.find('\0') == std::string::npos &&
           g_ascii_strcasecmp(path.c_str() + path.size() - suffix.size(), suffix.data()) == 0;
}

std::vector<NotebookSegment> parse_notebook(const std::string &markdown) {
    if (markdown.size() > max_file || !g_utf8_validate(markdown.data(), markdown.size(), nullptr))
        throw std::runtime_error("Expected UTF-8 up to 1 MiB");
    std::vector<NotebookSegment> result;
    std::istringstream input(markdown);
    NotebookSegment prose, cell;
    std::string line, opening;
    char marker = 0;
    size_t cells = 0, width = 0;
    auto emit_prose = [&] {
        if (!prose.text.empty()) {
            result.push_back(std::move(prose));
            prose = {};
        }
    };
    while (std::getline(input, line)) {
        if (line.ends_with('\r'))
            line.pop_back();
        auto first = line.find_first_not_of(' ');
        if (first <= 3 && (line[first] == '`' || line[first] == '~')) {
            auto symbol = line[first];
            auto end = std::min(line.find_first_not_of(symbol, first), line.size());
            auto info = std::string_view(line).substr(end);
            if (!marker && end - first >= 3 && (symbol != '`' || info.find('`') == std::string_view::npos)) {
                if (++cells > 128)
                    throw std::runtime_error("Notebook exceeds 128 cells");
                marker = symbol;
                width = end - first;
                cell.code = true;
                cell.language = first_word(info);
                for (char &c : cell.language)
                    c = g_ascii_tolower(c);
                opening = line;
                continue;
            }
            if (symbol == marker && end - first >= width && first_word(info).empty()) {
                emit_prose();
                cell.runnable = runnable(cell);
                result.push_back(std::move(cell));
                cell = {};
                marker = 0;
                continue;
            }
        }
        auto &text = marker ? cell.text : prose.text;
        text += line;
        text += '\n';
        if (text.size() > max_cell)
            throw std::runtime_error("Segment exceeds 256 KiB");
    }
    // An unterminated fence remains visible, including its opening line, and
    // never exposes nested examples as runnable cells.
    if (marker) {
        prose.text += opening + '\n' + cell.text;
        if (prose.text.size() > max_cell)
            throw std::runtime_error("Segment exceeds 256 KiB");
    }
    emit_prose();
    return result;
}

void notebook(GtkWindow *parent, std::string initial_dir, std::string file, std::string shell) {
    using namespace ui;
    if (file.empty()) {
        auto *chooser = gtk_file_dialog_new();
        gtk_file_dialog_set_title(chooser, "Open notebook");
        auto *filter = gtk_file_filter_new();
        gtk_file_filter_add_suffix(filter, "jtnb.md");
        auto *filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
        g_list_store_append(filters, filter);
        gtk_file_dialog_set_filters(chooser, G_LIST_MODEL(filters));
        g_object_unref(filter);
        g_object_unref(filters);
        auto *dir = g_file_new_for_path(initial_dir.c_str());
        gtk_file_dialog_set_initial_folder(chooser, dir);
        g_object_unref(dir);
        struct Request {
            std::string shell;
            GWeakRef parent{};
        };
        auto *req = new Request{shell};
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
                        notebook(parent, {}, path, request->shell);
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
    auto *body = column(0);
    auto *d = dialog(parent, "Temper · Notebook", 760, 640, body);
    auto *toolbar = add(body, pad(row(), 12));
    add(body, scroll(list));
    auto batch = std::make_shared<Batch>();
    batch->status = add(toolbar, expand(label("", "caption")));
    batch->run = add(toolbar, button("Run All", [d, batch] { batch->review(d); }));
    add(toolbar, button("Stop All", [batch] { batch->stop_all(); }));
    connect(GTK_WIDGET(d), "unmap", [batch] {
        batch->active = false;
        for (auto *c : batch->cells)
            c->finish(true, false);
        batch->cells.clear();
    });
    try {
        if (!g_path_is_absolute(file.c_str()))
            file = take(g_build_filename(initial_dir.c_str(), file.c_str(), nullptr));
        auto items = parse_notebook(read_file(file));
        auto cwd = take(g_path_get_dirname(file.c_str()));
        auto *where =
            add(list, label("Review each cell before running it. Commands run locally in " + cwd, "caption"));
        gtk_label_set_ellipsize(GTK_LABEL(where), PANGO_ELLIPSIZE_NONE);
        gtk_label_set_wrap(GTK_LABEL(where), true);
        gtk_label_set_wrap_mode(GTK_LABEL(where), PANGO_WRAP_WORD_CHAR);
        if (items.empty())
            add(list, label("Empty notebook"));
        for (auto &item : items) {
            if (auto *cell = show_segment(list, item, cwd, shell)) {
                batch->cells.push_back(cell);
                cell->on_finish = [cell, weak = std::weak_ptr(batch)](bool ok, bool cancelled) {
                    if (auto b = weak.lock())
                        b->finished(cell, ok, cancelled);
                };
            }
        }
    } catch (const std::exception &e) {
        add(list, label(e.what(), "bad"));
    }
    visible(toolbar, !batch->cells.empty());
    gtk_window_present(d);
}
} // namespace temper
