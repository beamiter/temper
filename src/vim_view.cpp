#include "vim_view.hpp"
#include "ide.hpp"
#include "ui.hpp"
#include "vim_bridge.hpp"
#include "vim_language.hpp"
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
    unsigned serial = 0;
    gint64 deadline = 0;
    function<void(LanguageReply)> pending;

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
        auto source = string(vim_bridge) + vim_language;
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
                if (line.starts_with('T')) {
                    receive_reply(line);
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

    bool tick() {
        auto t = terminal.lock();
        if (!t)
            return false;
        if (listener >= 0)
            accept_vim(t->vte);
        bool changed = false;
        bool connected = peer < 0 ? g_get_monotonic_time() - launched < 15 * G_USEC_PER_SEC : drain(changed);
        if (!connected) {
            finish({"offline"});
            if (peer >= 0)
                close(peer);
            peer = -1;
            clean();
        }
        if (pending && g_get_monotonic_time() > deadline)
            finish({"timeout"});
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
    auto *handle = static_cast<weak_ptr<Viewer> *>(g_object_get_data(G_OBJECT(vte), viewer_key));
    auto view = handle ? handle->lock() : nullptr;
    auto *pty = vte_terminal_get_pty(vte);
    if (!view || view->peer < 0 || !pty || tcgetpgrp(vte_pty_get_fd(pty)) != view->vim_pid)
        return deliver(std::move(reply), {"offline"});
    if (view->pending)
        return deliver(std::move(reply), {"busy"});
    if (action < LanguageAction::Inspect || action > LanguageAction::Rename ||
        (action == LanguageAction::Rename ? !identifier(name) : !name.empty()))
        return deliver(std::move(reply), {"invalid"});
    // A short deadline also travels to Vim. A blocked editor must not apply
    // an old confirmed edit after the UI has reported a timeout.
    auto request = "T" + to_string(++view->serial) + " " + to_string(int(action)) + " " + to_string(ticket) +
                   " " + to_string(g_get_real_time() / G_USEC_PER_SEC + 3) + " " +
                   (name.empty() ? "-" : string(name)) + "\n";
    auto n = send(view->peer, request.data(), request.size(), MSG_DONTWAIT | MSG_NOSIGNAL);
    if (n != ssize_t(request.size())) {
        // Never append another frame to an incomplete command.
        if (n > 0)
            shutdown(view->peer, SHUT_RDWR);
        return deliver(std::move(reply), {"offline"});
    }
    view->deadline = g_get_monotonic_time() + 4 * G_USEC_PER_SEC;
    view->pending = std::move(reply);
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
