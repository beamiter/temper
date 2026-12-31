#include "terminal.hpp"
#include "media.hpp"
#include "shells.hpp"
#include "ui.hpp"
#include <algorithm>
#include <array>
#include <fcntl.h>
#include <filesystem>
#include <glib-unix.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace temper {
using namespace std;

// A separate pipe carries metadata. Output printed by a command, including
// OSC title changes, never supplies a history entry or a command to execute.
string bash_integration() {
    return R"SH(
if [[ $- == *i* && -z ${__temper_loaded-} ]]; then
    __temper_loaded=1
    __temper_fd=${TEMPER_HOOK_FD-}
    unset TEMPER_HOOK_FD
    __temper_start() {
        local cmd
        cmd=$(HISTTIMEFORMAT='' builtin history 1)
        if [[ $HISTCMD != "${__temper_lastcmd-}" && $cmd =~ ^[[:space:]]*[0-9]+[\ *][[:space:]](.*)$ ]]; then
            cmd=${BASH_REMATCH[1]}
        else
            cmd=''
        fi
        if [[ ${__temper_fd-} == 9 ]]; then
            printf 'B\0%s\0%s\0' "$PWD" "$cmd" >&9
        fi
        printf '\033]133;C\007'
    }
    __temper_end() {
        local code=$?
        __temper_lastcmd=$HISTCMD
        if [[ ${__temper_fd-} == 9 ]]; then
            printf 'E\0%s\0%s\0' "$PWD" "$code" >&9
        fi
        printf '\033]133;D;%s\007\033]133;A\007' "$code"
        return "$code"
    }
    PS0='$( __temper_start )'"${PS0-}"
    PROMPT_COMMAND=(__temper_end "${PROMPT_COMMAND[@]}")
fi
)SH";
}

Terminal::Terminal() : vte(VTE_TERMINAL(g_object_ref_sink(vte_terminal_new()))) {
    vte_terminal_set_allow_hyperlink(vte, true);
    if (vte_get_feature_flags() & VTE_FEATURE_FLAG_SIXEL)
        vte_terminal_set_enable_sixel(vte, true);
    vte_terminal_set_scroll_on_keystroke(vte, true);
    vte_terminal_set_scroll_on_output(vte, false);
    vte_terminal_set_mouse_autohide(vte, true);
    vte_terminal_set_word_char_exceptions(vte, "-#%&+,./=?@_~:");
    vte_terminal_set_size(vte, 80, 24);
    gtk_widget_set_focusable(widget(), true);
    g_signal_connect(vte, "contents-changed",
                     G_CALLBACK(+[](VteTerminal *, Terminal *t) { t->observe_columns(); }), this);
    g_signal_connect(vte, "child-exited", G_CALLBACK(+[](VteTerminal *, int status, Terminal *t) {
                         t->pid_ = 0;
                         // The GUI may remove the last reference as part of closing a pane.
                         auto owner = t->shared_from_this();
                         if (t->exited)
                             t->exited(status);
                     }),
                     this);
}

Terminal::~Terminal() {
    g_signal_handlers_disconnect_by_data(vte, this);
    detach_media(vte);
    g_cancellable_cancel(cancel_);
    g_object_unref(cancel_);
    if (source_)
        g_source_remove(source_);
    if (pipe_ >= 0)
        close(pipe_);
    g_object_unref(vte);
}

// VTE resolves its working directory asynchronously and can fall back to
// HOME. For a reviewed worktree, require its exact inode before exec. Keep a
// duplicate alive in the parent until the spawn operation releases the data.
namespace {
struct ExpectedDirectory {
    int fd;
    struct stat identity{};
    ~ExpectedDirectory() {
        if (fd >= 0)
            close(fd);
    }
    static void check(gpointer data) {
        const auto &expected = static_cast<ExpectedDirectory *>(data)->identity;
        struct stat here{};
        if (stat(".", &here) || here.st_dev != expected.st_dev || here.st_ino != expected.st_ino)
            _exit(125);
    }
    static void release(gpointer data) { delete static_cast<ExpectedDirectory *>(data); }
};
} // namespace

void Terminal::spawn(string cwd, vector<string> argv, bool integrate, int directory_fd) {
    ExpectedDirectory *expected = nullptr;
    if (directory_fd >= 0) {
        expected = new ExpectedDirectory{fcntl(directory_fd, F_DUPFD_CLOEXEC, 3)};
        if (expected->fd < 0 || fstat(expected->fd, &expected->identity) ||
            !S_ISDIR(expected->identity.st_mode)) {
            delete expected;
            vte_terminal_feed(vte, "Task directory unavailable.\r\n", -1);
            return;
        }
    }
    auto setup = expected ? ExpectedDirectory::check : nullptr;
    auto release = expected ? ExpectedDirectory::release : nullptr;
    cwd_ = std::move(cwd);
    explicit_command_ = argv.size() > 1 || !integrate;
    vector<int> fds, mapped;
    vector<const char *> env = {"COLORTERM=truecolor", "TERM=xterm-256color", "TERM_PROGRAM=Temper",
                                "JTERM_JVIDE_TUI=title-v1"};
    auto shell = filesystem::path(argv.front()).filename().string();
    if (integrate && argv.size() == 1 && (shell == "bash" || shell == "fish" || shell == "zsh")) {
        const string script =
            (shell == "bash" ? "[[ ! -f ~/.bashrc ]] || source ~/.bashrc\n" : "") + shell_integration(shell);
        int fd = memfd_create("temper-shell", MFD_CLOEXEC), p[2];
        if (fd >= 0 && write(fd, script.data(), script.size()) == ssize_t(script.size()) &&
            lseek(fd, 0, SEEK_SET) == 0 && pipe2(p, O_CLOEXEC) == 0) {
            pipe_ = p[0];
            fcntl(pipe_, F_SETFL, O_NONBLOCK);
            fds = {fd, p[1]};
            mapped = {8, 9};
            if (shell == "bash")
                argv.insert(argv.end(), {"--rcfile", "/proc/self/fd/8", "-i"});
            else if (shell == "fish")
                argv.insert(argv.end(), {"-i", "-C", "source /proc/self/fd/8"});
            // Zsh users opt in by sourcing /proc/self/fd/8 from .zshrc.
            // Avoid modifying ZDOTDIR or the user's files.
            else
                argv.push_back("-i");
            env.push_back("TEMPER_HOOK_FD=9");
            source_ = g_unix_fd_add(
                pipe_, GIOCondition(G_IO_IN | G_IO_HUP | G_IO_ERR),
                [](int, GIOCondition flags, gpointer data) -> gboolean {
                    auto *self = static_cast<Terminal *>(data);
                    self->consume();
                    if ((flags & (G_IO_HUP | G_IO_ERR)) == 0)
                        return G_SOURCE_CONTINUE;
                    self->source_ = 0;
                    return G_SOURCE_REMOVE;
                },
                this);
        } else if (fd >= 0)
            close(fd);
    }
    env.push_back(nullptr);
    vector<const char *> args;
    for (auto &arg : argv)
        args.push_back(arg.c_str());
    args.push_back(nullptr);
    using Weak = weak_ptr<Terminal>;
    if (auto *pty = media_pty(vte)) {
        vte_pty_spawn_with_fds_async(
            pty, cwd_.c_str(), args.data(), env.data(), fds.data(), int(fds.size()), mapped.data(),
            int(mapped.size()), G_SPAWN_SEARCH_PATH, setup, expected, release, 10000, cancel_,
            [](GObject *source, GAsyncResult *result, gpointer data) {
                unique_ptr<Weak> weak(static_cast<Weak *>(data));
                auto t = weak->lock();
                GPid pid = 0;
                g_autoptr(GError) error = nullptr;
                if (!vte_pty_spawn_finish(VTE_PTY(source), result, &pid, &error)) {
                    if (t) {
                        string message = string("Could not start terminal: ") + error->message + "\r\n";
                        vte_terminal_feed(t->vte, message.data(), message.size());
                    }
                    return;
                }
                if (!t) {
                    g_child_watch_add(pid, [](GPid p, int, gpointer) { g_spawn_close_pid(p); }, nullptr);
                    return;
                }
                t->pid_ = pid;
                start_media(t->vte, pid);
                vte_terminal_watch_child(t->vte, pid);
            },
            new Weak(weak_from_this()));
        return;
    }
    vte_terminal_spawn_with_fds_async(
        vte, VTE_PTY_DEFAULT, cwd_.c_str(), args.data(), env.data(), fds.data(), int(fds.size()),
        mapped.data(), int(mapped.size()), G_SPAWN_SEARCH_PATH, setup, expected, release, 10000, cancel_,
        [](VteTerminal *v, GPid pid, GError *error, void *data) {
            unique_ptr<Weak> weak(static_cast<Weak *>(data));
            auto t = weak->lock();
            if (!t || !v)
                return;
            if (error) {
                string message = string("Could not start terminal: ") + error->message + "\r\n";
                vte_terminal_feed(v, message.c_str(), -1);
            } else
                t->pid_ = pid;
        },
        new Weak(weak_from_this()));
}

void Terminal::observe_columns() {
    auto cols = vte_terminal_get_column_count(vte);
    if (cols == columns_)
        return;
    // A wrapped line above a command may move a different, identical
    // command into the recorded row. Never reuse pre-reflow coordinates,
    // including records brought back by Undo or a resize back to the old width.
    if (columns_)
        reflow_through_ = sequence_;
    columns_ = cols;
}

bool Terminal::row_current(std::uint64_t record) {
    observe_columns();
    return record > reflow_through_ && record <= sequence_;
}

void Terminal::note_input() {
    if (begin_)
        return;
    long row;
    vte_terminal_get_cursor_position(vte, nullptr, &row);
    first_ = row + 1;
}

void Terminal::consume() {
    char data[8192];
    for (int count = 0; count < 16; ++count) {
        auto size = read(pipe_, data, sizeof data);
        if (size <= 0)
            break;
        buffer_.append(data, size);
    }
    while (true) {
        vector<string> fields;
        size_t pos = 0;
        for (int i = 0; i < 3; ++i) {
            auto end = buffer_.find('\0', pos);
            if (end == string::npos) {
                if (buffer_.size() > 1024 * 1024)
                    buffer_.clear();
                return;
            }
            fields.emplace_back(ui::take(g_utf8_make_valid(buffer_.data() + pos, end - pos)));
            pos = end + 1;
        }
        buffer_.erase(0, pos);
        event(fields);
    }
}

void Terminal::event(const vector<string> &fields) {
    if (fields[0] == "B") {
        observe_columns();
        ++sequence_;
        private_record_ = false;
        before_ = fields[1];
        command_ = fields[2];
        begin_ = g_get_monotonic_time();
        if (started)
            started();
        return;
    }
    if (fields[0] != "E")
        return;
    cwd_ = fields[1];
    if (!begin_)
        return;
    Block b{command_,
            {},
            before_,
            int(g_ascii_strtoll(fields[2].c_str(), nullptr, 10)),
            g_get_real_time() / 1000,
            (g_get_monotonic_time() - begin_) / 1000};
    b.private_record = private_record_;
    // Drain pending VTE updates before taking a snapshot. Never associate a
    // newer command's output with an older command during rapid input.
    ui::later(
        [weak = weak_from_this(), first = first_, seq = sequence_, block = std::move(b)]() mutable {
            if (auto t = weak.lock())
                t->finish(std::move(block), first, seq);
        },
        55);
    begin_ = 0;
    first_ = -1;
}

namespace {
string terminal_line(VteTerminal *vte, long pos) {
    string s = ui::take(vte_terminal_get_text_range_format(vte, VTE_FORMAT_TEXT, pos, 0, pos,
                                                           vte_terminal_get_column_count(vte), nullptr));
    if (s.ends_with('\n'))
        s.pop_back();
    return s;
}

// A slow PROMPT_COMMAND can leave an unterminated output row visible
// before the actual prompt. Complete lines are already frozen. Only accept
// the exact same row plus the old prompt, never a new command or draft.
struct PendingTail {
    weak_ptr<Terminal> owner;
    Block block;
    long first, row;
    string text, prompt;

    void check(unsigned remaining) {
        auto t = owner.lock();
        if (!t)
            return;
        long cursor;
        vte_terminal_get_cursor_position(t->vte, nullptr, &cursor);
        if (cursor == row && t->last_sequence() == block.id && t->row_current(block.id)) {
            auto now = terminal_line(t->vte, row);
            if (now == text + prompt)
                block.output += text;
            else if (remaining && now == text) {
                ui::later([state = std::move(*this), remaining]() mutable { state.check(remaining - 1); },
                          40);
                return;
            }
        }
        if (t->completed)
            t->completed(std::move(block), first);
    }
};
} // namespace

void Terminal::finish(Block block, long first, unsigned sequence, unsigned attempts) {
    long row, column;
    vte_terminal_get_cursor_position(vte, &column, &row);
    // The metadata pipe can become readable before VTE has rendered the
    // output. In particular, a resize can leave the cursor on the empty
    // row just after Enter. Let the next prompt arrive before snapshotting.
    // A shell with an empty prompt still completes after the bounded wait.
    if (sequence == sequence_ && first >= 0 && (row < first || column == 0) && attempts < 8) {
        ui::later(
            [weak = weak_from_this(), first, sequence, attempts, b = std::move(block)]() mutable {
                if (auto t = weak.lock())
                    t->finish(std::move(b), first, sequence, attempts + 1);
            },
            40);
        return;
    }
    block.id = sequence;
    block.output_available = first >= 0 && sequence == sequence_ && row >= first;
    if (first >= 0 && row > first && sequence == sequence_) {
        // The end column is exclusive. Stop at the start of the prompt
        // row to keep the last line break without copying any prompt text.
        auto text = ui::take(vte_terminal_get_text_range_format(vte, VTE_FORMAT_TEXT, max(first, row - 3000),
                                                                0, row, 0, nullptr));
        if (text.size() > 256 * 1024 || row - first > 3000) {
            block.output_truncated = true;
            text = ui::take(
                g_utf8_make_valid(text.c_str() + max<ssize_t>(0, ssize_t(text.size()) - 256 * 1024), -1));
            text = "[... truncated ...]\n" + text;
        }
        block.output = std::move(text);
    }
    if (block.output_available && !block.command.empty() && first > 0) {
        auto prompt = terminal_line(vte, first - 1);
        if (prompt.ends_with(block.command)) {
            prompt.resize(prompt.size() - block.command.size());
            if (!prompt.empty()) {
                auto last = terminal_line(vte, row);
                if (last.ends_with(prompt))
                    block.output += last.substr(0, last.size() - prompt.size());
                // If the previous command had no final newline its output
                // precedes the prompt on the input row. The new prompt is
                // already visible as that prefix's suffix. Publish the card
                // immediately so the next navigation key sees it.
                else if (!last.empty() && !prompt.ends_with(last) && attempts < 8) {
                    PendingTail tail{weak_from_this(), std::move(block), first, row,
                                     std::move(last),  std::move(prompt)};
                    tail.check(8 - attempts);
                    return;
                }
            }
        }
    }
    if (completed)
        completed(std::move(block), first);
}

bool Terminal::busy() const {
    if (!alive())
        return false;
    if (explicit_command_ || begin_)
        return true;
    auto *pty = media_pty(vte);
    if (!pty)
        pty = vte_terminal_get_pty(vte);
    auto fg = pty ? tcgetpgrp(vte_pty_get_fd(pty)) : -1;
    return fg > 0 && fg != pid_;
}

string Terminal::cwd() const {
    if (alive()) {
        error_code ec;
        auto current = filesystem::read_symlink("/proc/" + to_string(pid_) + "/cwd", ec);
        if (!ec && current.is_absolute())
            return current.string();
    }
    return cwd_;
}
string Terminal::title() const {
    auto *t = vte_terminal_get_termprop_string(vte, VTE_TERMPROP_XTERM_TITLE, nullptr);
    return t && *t ? t : "";
}
string Terminal::text() const {
    long row;
    vte_terminal_get_cursor_position(vte, nullptr, &row);
    return ui::take(vte_terminal_get_text_range_format(vte, VTE_FORMAT_TEXT, max(0L, row - 5000), 0,
                                                       row + vte_terminal_get_row_count(vte),
                                                       vte_terminal_get_column_count(vte), nullptr));
}
void Terminal::paste(const string &text) const {
    vte_terminal_paste_text(vte, text.c_str());
}
} // namespace temper
