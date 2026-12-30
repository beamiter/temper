#include "vim_view.hpp"
#include "file_access.hpp"
#include "ide.hpp"
#include "project_search.hpp"
#include "ui.hpp"
#include "vim_bridge.hpp"
#include "vim_language.hpp"
#include "vim_pick_script.hpp"
#include <fcntl.h>
#include <sstream>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace temper {
namespace {
using namespace std;
using vim::LanguageAction;
using vim::LanguageReply;
constexpr char viewer_key[] = "temper-vim-viewer";

void deliver(function<void(LanguageReply)> callback, LanguageReply reply) {
    // A reply may dismiss a window. Finish draining the socket first.
    if (callback)
        ui::later([callback = std::move(callback), reply = std::move(reply)] { callback(reply); });
}

struct Switch {
    GWeakRef button;
    explicit Switch(GtkWidget *w) { g_weak_ref_init(&button, w); }
    ~Switch() { g_weak_ref_clear(&button); }
};

struct Viewer {
    weak_ptr<Terminal> terminal;
    GtkWidget *area = nullptr;
    string directory, socket_path, script, incoming;
    int listener = -1, peer = -1;
    guint timer = 0;
    gint64 last = 0, launched = g_get_monotonic_time();
    pid_t vim_pid = 0;
    bool native = false;
    vim::Frame frame;
    vim::Position position;
    gint64 position_time = 0;
    unsigned serial = 0;
    gint64 deadline = 0;
    function<void(LanguageReply)> pending;
    bool listing = false;

    // A large quickfix list may not fit in the socket buffer. Keep at most
    // one bounded frame in flight. Only a complete line can be applied by Vim.
    string outgoing;
    size_t sent = 0;
    bool flush() {
        if (outgoing.empty())
            return true;
        auto n = send(peer, outgoing.data() + sent, outgoing.size() - sent, MSG_DONTWAIT | MSG_NOSIGNAL);
        if (n < 0)
            return errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK;
        if (!n)
            return false;
        sent += size_t(n);
        if (sent == outgoing.size()) {
            outgoing.clear();
            sent = 0;
        }
        return true;
    }

    void finish(LanguageReply result) { deliver(exchange(pending, {}), std::move(result)); }
    void receive_reply(string_view line) {
        if (!pending || line.size() > 224)
            return;
        istringstream stream{string(line.substr(1))};
        LanguageReply result;
        string extra;
        if (!(stream >> result.ticket >> result.status >> result.capabilities >> result.symbol) ||
            result.ticket != serial || stream >> extra)
            return;
        if (result.capabilities.size() != 5 || result.capabilities.find_first_not_of("012") != string::npos ||
            (result.symbol != "-" && !vim::identifier(result.symbol)))
            return finish({"error"});
        finish(std::move(result));
    }

    void clean() {
        if (listener >= 0)
            close(listener);
        listener = -1;
        if (!socket_path.empty())
            unlink(socket_path.c_str());
        if (!script.empty())
            unlink(script.c_str());
        if (!directory.empty())
            rmdir(directory.c_str());
        socket_path.clear();
        script.clear();
        directory.clear();
    }
    ~Viewer() {
        finish({"offline"});
        if (timer)
            g_source_remove(timer);
        if (peer >= 0)
            close(peer);
        clean();
    }

    bool prepare(vector<string> &argv) {
        // The temporary directory contains the one-shot Vimscript and socket
        // only. Buffer contents never become files or command-line arguments.
        auto *temp = g_dir_make_tmp("temper-vim-XXXXXX", nullptr);
        if (!temp)
            return false;
        directory = temp;
        g_free(temp);
        struct stat st{};
        if (stat(directory.c_str(), &st) || st.st_uid != geteuid() || (st.st_mode & 077))
            return false;
        socket_path = directory + "/view";
        script = directory + "/bridge.vim";
        sockaddr_un address{};
        if (socket_path.size() >= sizeof(address.sun_path))
            return false;
        address.sun_family = AF_UNIX;
        memcpy(address.sun_path, socket_path.c_str(), socket_path.size() + 1);
        listener = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (listener < 0 || bind(listener, reinterpret_cast<sockaddr *>(&address), sizeof address) ||
            chmod(socket_path.c_str(), 0600) || listen(listener, 1))
            return false;
        int file = open(script.c_str(), O_CREAT | O_WRONLY | O_EXCL | O_CLOEXEC, 0600);
        if (file < 0)
            return false;
        auto source = string(vim_bridge) + vim_navigation + vim_pick_script + vim_language;
        auto written = write(file, source.data(), source.size());
        close(file);
        if (written != ssize_t(source.size()))
            return false;
        string escaped;
        constexpr char hex[] = "0123456789abcdef";
        for (unsigned char c : script) {
            escaped += "\\x";
            escaped += hex[c >> 4];
            escaped += hex[c & 15];
        }
        argv.insert(argv.begin() + 1, {"-c", "if has('vim9script') && has('channel') && has('timers') | "
                                             "silent! execute 'source ' . fnameescape(\"" +
                                                 escaped + "\") | endif"});
        return true;
    }

    void accept_vim(VteTerminal *vte) {
        auto *pty = vte_terminal_get_pty(vte);
        if (!pty)
            return;
        int fd = accept4(listener, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
        if (fd < 0)
            return;
        ucred cred{};
        socklen_t size = sizeof cred;
        if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &size) || size != sizeof cred ||
            cred.uid != geteuid() || cred.pid != tcgetpgrp(vte_pty_get_fd(pty))) {
            close(fd);
            return;
        }
        peer = fd;
        vim_pid = cred.pid;
        clean();
    }

    bool drain(bool &changed) {
        // Process at most 1 MiB per iteration. No unbounded queue on the UI thread.
        for (int i = 0; i < 32; ++i) {
            char bytes[32768];
            auto n = recv(peer, bytes, sizeof bytes, 0);
            if (n < 0)
                return errno == EAGAIN || errno == EINTR;
            if (!n)
                return false;
            incoming.append(bytes, n);
            size_t start = 0;
            for (;;) {
                auto end = incoming.find('\n', start);
                if (end == string::npos)
                    break;
                auto line = string_view(incoming).substr(start, end - start);
                if (line.starts_with('P') || line.starts_with('V')) {
                    auto prefix = line.front() + to_string(serial) + " ";
                    if (pending && line.starts_with(prefix))
                        finish({line.front() == 'P' ? "choices" : "peek", "00000", "-", serial,
                                string(line.substr(prefix.size()))});
                    start = end + 1;
                    continue;
                }
                if (line.starts_with('T')) {
                    receive_reply(line);
                    start = end + 1;
                    continue;
                }
                if (line.starts_with('N')) {
                    if (line.size() > 48)
                        return false;
                    istringstream input{string(line.substr(1))};
                    string extra;
                    if (!(input >> position.ticket >> position.line >> position.column) || input >> extra ||
                        (position.ticket && (position.line < 1 || position.column < 1)))
                        return false;
                    position_time = g_get_monotonic_time();
                    start = end + 1;
                    continue;
                }
                auto old_x = frame.x, old_y = frame.y;
                string old_mode = frame.mode;
                if (!frame.receive(line))
                    return false;
                changed |= old_x != frame.x || old_y != frame.y || old_mode != frame.mode ||
                           incoming[start + 1] != '2';
                last = g_get_monotonic_time();
                start = end + 1;
            }
            incoming.erase(0, start);
            if (incoming.size() > 512 * 1024)
                return false;
        }
        return true;
    }

    // VTE reports a scrollback row and a screen cell, including any
    // number/sign columns. Only Vim knows the document byte position.
    void show_position(VteTerminal *vte) {
        auto *ref = static_cast<GWeakRef *>(g_object_get_data(G_OBJECT(vte), "vim-status"));
        g_autoptr(GtkLabel) label = ref ? GTK_LABEL(g_weak_ref_get(ref)) : nullptr;
        if (!label)
            return;
        string text = "Vim 9";
        if (position.ticket)
            text += "  ·  " + to_string(position.line) + ":" + to_string(position.column);
        gtk_label_set_text(label, text.c_str());
        gtk_widget_set_tooltip_text(GTK_WIDGET(label),
                                    position.ticket ? "Vim line and UTF-8 byte column" : nullptr);
    }

    bool tick() {
        auto t = terminal.lock();
        if (!t)
            return false;
        if (listener >= 0)
            accept_vim(t->vte);
        auto previous = position.ticket;
        bool changed = false;
        bool connected =
            peer < 0 ? g_get_monotonic_time() - launched < 15 * G_USEC_PER_SEC : (flush() && drain(changed));
        if (!connected) {
            finish({"offline"});
            if (peer >= 0)
                close(peer);
            peer = -1;
            position = {};
            clean();
        }
        if (previous != position.ticket)
            show_position(t->vte);
        if (pending && g_get_monotonic_time() > deadline) {
            // A second request must never become the suffix of a partial one.
            if (!outgoing.empty() && sent)
                shutdown(peer, SHUT_RDWR);
            outgoing.clear();
            sent = 0;
            finish({"timeout"});
        }
        bool visible = connected && last && g_get_monotonic_time() - last < 600000 && frame.fits(t->vte);
        if (visible) {
            auto *pty = vte_terminal_get_pty(t->vte);
            visible = pty && tcgetpgrp(vte_pty_get_fd(pty)) == vim_pid;
        }
        auto *ref = static_cast<Switch *>(g_object_get_data(G_OBJECT(t->vte), "vim-render-switch"));
        auto *toggle = ref ? GTK_TOGGLE_BUTTON(g_weak_ref_get(&ref->button)) : nullptr;
        if (toggle) {
            bool enabled = gtk_toggle_button_get_active(toggle);
            visible &= enabled;
            string label = visible ? "Pango" : "VTE";
            if (gtk_button_get_label(GTK_BUTTON(toggle)) != label)
                gtk_button_set_label(GTK_BUTTON(toggle), label.c_str());
            const char *tip =
                visible    ? "Vim buffer · GTK/Pango and GUI highlights. Click to use VTE."
                : !enabled ? "Compatibility view selected. Click to enable native rendering."
                           : "Live Vim terminal · native rendering resumes for supported buffer views.";
            if (g_strcmp0(gtk_widget_get_tooltip_text(GTK_WIDGET(toggle)), tip))
                gtk_widget_set_tooltip_text(GTK_WIDGET(toggle), tip);
            g_object_unref(toggle);
        }
        if (native != visible) {
            native = visible;
            gtk_widget_set_visible(area, native);
            changed = true;
        }
        if (visible && changed)
            gtk_widget_queue_draw(area);
        return connected;
    }
};

shared_ptr<Viewer> foreground(VteTerminal *vte) {
    auto *handle = static_cast<weak_ptr<Viewer> *>(g_object_get_data(G_OBJECT(vte), viewer_key));
    auto view = handle ? handle->lock() : nullptr;
    auto *pty = vte_terminal_get_pty(vte);
    if (!view || view->peer < 0 || !pty || tcgetpgrp(vte_pty_get_fd(pty)) != view->vim_pid ||
        !vte_terminal_get_input_enabled(vte))
        return {};
    return view;
}

void request(VteTerminal *vte, char type, int action, unsigned ticket, string_view parameter,
             function<void(LanguageReply)> reply) {
    auto view = foreground(vte);
    if (!view)
        return deliver(std::move(reply), {"offline"});
    if (view->pending) {
        // Reopening a picker can overtake a read from the dismissed one.
        // Only supersede a fully transmitted list request. The old response
        // carries a different serial and may no longer publish any rows.
        if (type != 'P' || !view->listing || !view->outgoing.empty())
            return deliver(std::move(reply), {"busy"});
        view->finish({"changed"});
    }
    view->listing = type == 'P' || type == 'V';
    // A blocked editor must not apply a request after the UI reports a timeout.
    auto command = type + to_string(++view->serial) + " " + to_string(action) + " " + to_string(ticket) +
                   " " + to_string(g_get_real_time() / G_USEC_PER_SEC + 3) + " " + string(parameter) + "\n";
    view->outgoing = std::move(command);
    if (!view->flush()) {
        shutdown(view->peer, SHUT_RDWR);
        return deliver(std::move(reply), {"offline"});
    }
    view->deadline = g_get_monotonic_time() + 4 * G_USEC_PER_SEC;
    view->pending = std::move(reply);
}
} // namespace

bool vim::identifier(string_view name) {
    if (name.empty() || name.size() > 128 || g_ascii_isdigit(name.front()))
        return false;
    for (char c : name)
        if (c != '_' && !g_ascii_isalnum(c))
            return false;
    return true;
}

void vim::language_request(VteTerminal *vte, LanguageAction action, unsigned ticket, string_view name,
                           function<void(LanguageReply)> reply) {
    if (action < LanguageAction::Inspect || action > LanguageAction::Rename ||
        (action == LanguageAction::Rename ? !identifier(name) : !name.empty()))
        return deliver(std::move(reply), {"invalid"});
    request(vte, 'T', int(action), ticket, name.empty() ? "-" : name, std::move(reply));
}

vim::Position vim::navigation_state(VteTerminal *vte) {
    auto view = foreground(vte);
    if (!view || g_get_monotonic_time() - view->position_time >= 600000)
        return {};
    return view->position;
}

// While a modal picker owns focus, a busy Vim can delay a heartbeat.
// Only reuse the original context for a bounded, token-checked request.
// Vim repeats NavigationState at dispatch and rejects any changed target.
bool vim::same_context(VteTerminal *vte, unsigned ticket) {
    auto view = foreground(vte);
    return ticket && view && view->position.ticket == ticket &&
           g_get_monotonic_time() - view->position_time < 3 * G_USEC_PER_SEC;
}

void vim::navigate(VteTerminal *vte, IdeAction action, Position target, function<void(LanguageReply)> reply) {
    if (action < IdeAction::GoTo || action > IdeAction::Quickfix || !target.ticket || target.line < 1 ||
        target.column < 1)
        return deliver(std::move(reply), {"invalid"});
    request(vte, 'N', int(action), target.ticket, to_string(target.line) + ":" + to_string(target.column),
            std::move(reply));
}

void vim::open_file(VteTerminal *vte, Position target, const string &path,
                    function<void(LanguageReply)> reply) {
    if (!target.ticket || target.line < 0 || target.column < 0 || (!target.line && target.column) ||
        path.size() > 4095 || path.find('\0') != string::npos || !local::valid_path(path))
        return deliver(std::move(reply), {"invalid"});
    local::Fd file{local::lookup(path)};
    struct stat info{};
    if (file.fd < 0 || fstat(file.fd, &info) || !S_ISREG(info.st_mode))
        return deliver(std::move(reply), {"invalid"});
    if (target.line && !target.column)
        target.column = 1;
    // A single, validated path is data in this frame. Never send an Ex command.
    request(vte, 'F', 0, target.ticket, to_string(target.line) + ":" + to_string(target.column) + " " + path,
            std::move(reply));
}

void vim::publish_search(VteTerminal *vte, unsigned ticket, const vector<project_search::Match> &matches,
                         function<void(LanguageReply)> reply, bool build) {
    if (!ticket || matches.empty() || matches.size() > 500)
        return deliver(std::move(reply), {"invalid"});
    string payload;
    for (const auto &match : matches) {
        if (match.line < 1 || match.column < 1 || match.path.size() > 4095 ||
            match.path.find('\0') != string::npos || !local::valid_path(match.path) ||
            match.snippet.size() > 256 ||
            !g_utf8_validate(match.snippet.data(), match.snippet.size(), nullptr))
            return deliver(std::move(reply), {"invalid"});
        for (auto *p = match.snippet.c_str(); *p; p = g_utf8_next_char(p))
            if (local::unsafe(g_utf8_get_char(p)))
                return deliver(std::move(reply), {"invalid"});
        if (!payload.empty())
            payload += '\t';
        payload +=
            match.path + '\t' + to_string(match.line) + '\t' + to_string(match.column) + '\t' + match.snippet;
        if (payload.size() > 600 * 1024)
            return deliver(std::move(reply), {"invalid"});
    }
    request(vte, 'Q', int(build), ticket, payload, std::move(reply));
}

void vim::list_choices(VteTerminal *vte, unsigned ticket, Source kind, function<void(Choices)> reply) {
    if (!ticket || kind < Source::Quickfix || (kind > Source::Document && kind != Source::GitHunks)) {
        reply({{}, "Invalid Vim list"});
        return;
    }
    request(vte, 'P', kind == Source::GitHunks ? 9 : int(kind), ticket, "-",
            [reply = std::move(reply)](LanguageReply result) {
                if (result.status == "choices")
                    reply(decode_choices(result.ticket, result.payload));
                else if (result.status == "modified")
                    reply({{}, "Save this file before inspecting its contents."});
                else if (result.status == "changed")
                    reply({{}, "Vim position changed. Reopen Quick open."});
                else
                    reply({{}, "Vim is unavailable. Return to Normal mode and refresh."});
            });
}

void vim::preview_choice(VteTerminal *vte, unsigned ticket, const Target &item, function<void(Peek)> reply) {
    if (!ticket || !item.snapshot || !item.slot || item.slot > 500 || item.line < 1 ||
        !local::valid_path(item.path))
        return reply({"Choose a current file location."});
    local::Fd pinned{local::lookup(item.path)};
    struct stat st{};
    if (pinned.fd < 0 || fstat(pinned.fd, &st) || !S_ISREG(st.st_mode))
        return reply({"File unavailable. Refresh the list."});
    request(vte, 'V', int(item.slot), ticket, to_string(item.snapshot) + " " + to_string(item.line),
            [reply = std::move(reply), line = item.line](LanguageReply result) {
                if (result.status == "peek")
                    reply(decode_peek(line, result.payload));
                else if (result.status == "large")
                    reply({"Cannot preview long lines or binary content."});
                else
                    reply({"The editor or list changed. Refresh to preview."});
            });
}

void vim::select_choice(VteTerminal *vte, unsigned ticket, const Target &item,
                        function<void(LanguageReply)> reply) {
    if (!ticket || !item.snapshot || !item.slot || item.slot > 500 || !local::valid_path(item.path))
        return deliver(std::move(reply), {"invalid"});
    local::Fd pinned{local::lookup(item.path)};
    struct stat st{};
    if (pinned.fd < 0 || fstat(pinned.fd, &st) || !S_ISREG(st.st_mode))
        return deliver(std::move(reply), {"invalid"});
    request(vte, 'J', int(item.slot), ticket, to_string(item.snapshot), std::move(reply));
}

GtkWidget *vim_render_switch(VteTerminal *vte) {
    auto *button = gtk_toggle_button_new_with_label("VTE");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(button), true);
    gtk_widget_set_tooltip_text(button, "Prefer native Vim buffer rendering");
    gtk_widget_set_size_request(button, 76, -1);
    g_signal_connect_object(button, "toggled", G_CALLBACK(+[](GtkToggleButton *, GtkWidget *terminal) {
                                gtk_widget_grab_focus(terminal);
                            }),
                            vte, G_CONNECT_DEFAULT);
    g_object_set_data_full(G_OBJECT(vte), "vim-render-switch", new Switch(button),
                           [](gpointer data) { delete static_cast<Switch *>(data); });
    return button;
}

void ide_native(const shared_ptr<Terminal> &term, GtkOverlay *surface, vector<string> &argv) {
    if (!term || argv.empty() || argv.front() != "vim" || (argv.size() > 1 && argv[1] != "--"))
        return;
    auto state = make_shared<Viewer>();
    if (!state->prepare(argv))
        return;
    auto *view = state.get();
    g_object_set_data_full(G_OBJECT(term->vte), viewer_key, new weak_ptr<Viewer>(state),
                           [](gpointer data) { delete static_cast<weak_ptr<Viewer> *>(data); });
    view->terminal = term;
    view->area = gtk_drawing_area_new();
    gtk_widget_set_name(view->area, "vim-buffer");
    gtk_widget_set_can_target(view->area, false);
    gtk_widget_set_visible(view->area, false);
    gtk_overlay_add_overlay(surface, view->area);
    gtk_drawing_area_set_draw_func(
        GTK_DRAWING_AREA(view->area),
        [](GtkDrawingArea *area, cairo_t *cr, int, int, gpointer data) {
            auto *self = static_cast<shared_ptr<Viewer> *>(data)->get();
            if (auto term = self->terminal.lock())
                self->frame.draw(GTK_WIDGET(area), cr, term->vte);
        },
        new shared_ptr<Viewer>(state), [](gpointer data) { delete static_cast<shared_ptr<Viewer> *>(data); });
    g_signal_connect_object(
        term->vte, "notify::has-focus",
        G_CALLBACK(+[](GObject *, GParamSpec *, GtkWidget *area) { gtk_widget_queue_draw(area); }),
        view->area, G_CONNECT_DEFAULT);
    view->timer = g_timeout_add(
        17,
        [](gpointer data) -> gboolean {
            auto *self = static_cast<Viewer *>(data);
            if (self->tick())
                return G_SOURCE_CONTINUE;
            self->timer = 0;
            return G_SOURCE_REMOVE;
        },
        view);
}
} // namespace temper
