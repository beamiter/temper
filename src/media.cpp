#include "media.hpp"
#include "inline_canvas.hpp"
#include "phone_guard.hpp"
#include "sixel.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <fcntl.h>
#include <glib-unix.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

namespace temper {
namespace {
constexpr auto key = "temper-media";
constexpr auto input_ready = GIOCondition(G_IO_IN | G_IO_HUP | G_IO_ERR);
constexpr auto output_ready = GIOCondition(G_IO_OUT | G_IO_HUP | G_IO_ERR);

struct Bridge {
    VteTerminal *vte;
    VtePty *process;
    int slave;
    pid_t shell_group = -1;
    guint read_child{}, read_user{}, write_child{}, resize{};
    std::string pending;
    std::vector<MediaEvent> events;
    InlineCanvas canvas;
    MediaParser parser;
    PhoneGuard guard;
    bool monitor_phone =
        g_strcmp0(g_getenv("JTERM_REMOTE"), "read") == 0 || g_strcmp0(g_getenv("JTERM_REMOTE"), "on") == 0;
    winsize last{};

    Bridge(VteTerminal *v, GtkOverlay *overlay, VtePty *pty, int fd)
        : vte(v), process(pty), slave(fd), canvas(v, overlay),
          parser([this](MediaEvent event) { events.emplace_back(std::move(event)); },
                 !vte_terminal_get_enable_sixel(v)) {
        synchronize();
    }
    ~Bridge() {
        for (auto source : {read_child, read_user, write_child, resize})
            if (source)
                g_source_remove(source);
        close(slave);
        g_object_unref(process);
    }
    int master() const { return vte_pty_get_fd(process); }
    void synchronize() {
        winsize current{};
        if (ioctl(slave, TIOCGWINSZ, &current) < 0 || !current.ws_row || !current.ws_col) {
            current.ws_col = vte_terminal_get_column_count(vte);
            current.ws_row = vte_terminal_get_row_count(vte);
        }
        if (!current.ws_xpixel)
            current.ws_xpixel = current.ws_col * vte_terminal_get_char_width(vte);
        if (!current.ws_ypixel)
            current.ws_ypixel = current.ws_row * vte_terminal_get_char_height(vte);
        if (current.ws_col && current.ws_row &&
            (current.ws_col != last.ws_col || current.ws_row != last.ws_row ||
             current.ws_xpixel != last.ws_xpixel || current.ws_ypixel != last.ws_ypixel) &&
            ioctl(master(), TIOCSWINSZ, &current) == 0)
            last = current;
    }
    void feed(std::string_view text) {
        if (monitor_phone) {
            auto old = guard.in_alternate();
            guard.inspect(text);
            if (old != guard.in_alternate())
                g_object_set_data(G_OBJECT(vte), "temper-phone-alternate",
                                  GINT_TO_POINTER(guard.in_alternate()));
        }
        if (!text.empty())
            vte_terminal_feed(vte, text.data(), text.size());
    }
    pid_t graphics_client() const {
        // Bash readline also uses noncanonical, no-echo mode. Never send
        // responses to the shell after the querying process has exited.
        pid_t group = tcgetpgrp(master());
        termios mode{};
        if (shell_group <= 0 || group <= 0 || group == shell_group || tcgetattr(master(), &mode) ||
            (mode.c_lflag & (ICANON | ECHO)))
            return -1;
        return group;
    }
    void reply(pid_t client, const MediaEvent &event, KittyStatus status) {
        // Only protocol constants and validated numeric fields can reach the
        // client. No input backlog, queued retries, or replies to a new job.
        if (client <= 0 || !event.kitty || !event.id || event.quiet >= 2 || !pending.empty() ||
            (event.quiet == 1 && status == KittyStatus::Ok))
            return;
        auto response = "\033_Gi=" + std::to_string(event.id);
        if (event.placement)
            response += ",p=" + std::to_string(event.placement);
        response += status == KittyStatus::Ok            ? ";OK\033\\"
                    : status == KittyStatus::Unsupported ? ";ENOTSUP\033\\"
                                                         : ";EINVAL\033\\";
        // Decoding can take long enough for the foreground owner to change.
        if (graphics_client() != client)
            return;
        auto written = write(master(), response.data(), response.size());
        (void)written;
    }
    void receive(std::string_view bytes, bool eof = false) {
        auto client = pending.empty() && !eof ? graphics_client() : -1;
        auto plain = eof ? parser.finish() : parser.feed(bytes, client);
        size_t begin = 0;
        for (auto &event : events) {
            auto end = std::clamp(event.offset, begin, plain.size());
            feed(std::string_view(plain).substr(begin, end - begin));
            if (event.kind == MediaEvent::Kind::Query) {
                if (client > 0 && event.quiet < 2)
                    reply(client, event, InlineCanvas::probe(event) ? KittyStatus::Ok : KittyStatus::Invalid);
            } else if (event.format == "sixel") {
                auto image =
                    decode_sixel({reinterpret_cast<const char *>(event.bytes.data()), event.bytes.size()});
                if (image)
                    feed(canvas.render(std::move(*image)));
            } else {
                feed(canvas.render(std::move(event), [&](const MediaEvent &request, KittyStatus status) {
                    reply(client, request, status);
                }));
            }
            begin = end;
        }
        events.clear();
        feed(std::string_view(plain).substr(begin));
    }
    bool output() {
        // Bound the work of any one ready source, including a child
        // continuously emitting plain text.
        std::array<char, 16384> bytes;
        for (int i = 0; i < 8; ++i) {
            ssize_t n = read(master(), bytes.data(), bytes.size());
            if (n > 0) {
                receive({bytes.data(), size_t(n)});
                continue;
            }
            if (n < 0 && (errno == EAGAIN || errno == EINTR))
                return true;
            receive({}, true);
            return false;
        }
        return true;
    }
    bool flush() {
        while (!pending.empty()) {
            auto n = write(master(), pending.data(), pending.size());
            if (n < 0 && errno == EINTR)
                continue;
            if (n < 0 && errno == EAGAIN)
                return true;
            if (n <= 0)
                return false;
            pending.erase(0, n);
        }
        return true;
    }
    void input() {
        read_user = g_unix_fd_add(
            slave, input_ready,
            [](int fd, GIOCondition, gpointer p) -> gboolean {
                auto *b = static_cast<Bridge *>(p);
                b->synchronize();
                char data[16384];
                auto n = read(fd, data, sizeof data);
                if (n < 0 && (errno == EAGAIN || errno == EINTR))
                    return G_SOURCE_CONTINUE;
                if (n <= 0) {
                    b->read_user = 0;
                    return G_SOURCE_REMOVE;
                }
                b->pending.assign(data, n);
                if (!b->flush()) {
                    b->read_user = 0;
                    return G_SOURCE_REMOVE;
                }
                if (b->pending.empty())
                    return G_SOURCE_CONTINUE;
                // Stop reading until the child has consumed this chunk. This
                // preserves paste order even if the process pauses input.
                b->read_user = 0;
                b->write_child = g_unix_fd_add(
                    b->master(), output_ready,
                    [](int, GIOCondition, gpointer p) -> gboolean {
                        auto *b = static_cast<Bridge *>(p);
                        if (b->flush()) {
                            if (!b->pending.empty())
                                return G_SOURCE_CONTINUE;
                            b->input();
                        }
                        b->write_child = 0;
                        return G_SOURCE_REMOVE;
                    },
                    b);
                return G_SOURCE_REMOVE;
            },
            this);
    }
    void start(GPid shell) {
        shell_group = getpgid(shell);
        synchronize();
        input();
        read_child = g_unix_fd_add(
            master(), input_ready,
            [](int, GIOCondition, gpointer p) -> gboolean {
                auto *b = static_cast<Bridge *>(p);
                if (b->output())
                    return G_SOURCE_CONTINUE;
                b->read_child = 0;
                return G_SOURCE_REMOVE;
            },
            this);
        resize = g_timeout_add(
            80,
            [](gpointer p) -> gboolean {
                static_cast<Bridge *>(p)->synchronize();
                return G_SOURCE_CONTINUE;
            },
            this);
    }
};

Bridge *bridge(VteTerminal *v) {
    return static_cast<Bridge *>(g_object_get_data(G_OBJECT(v), key));
}
} // namespace

bool attach_media(VteTerminal *term, GtkOverlay *overlay) {
    if (bridge(term))
        return true;
    g_autoptr(VtePty) child = vte_pty_new_sync(VTE_PTY_DEFAULT, nullptr, nullptr);
    g_autoptr(VtePty) display = vte_pty_new_sync(VTE_PTY_DEFAULT, nullptr, nullptr);
    if (!child || !display)
        return false;
    int master = vte_pty_get_fd(child);
    int packets = 0;
    int flags = fcntl(master, F_GETFL);
    if (flags < 0 || fcntl(master, F_SETFL, flags | O_NONBLOCK) < 0 || ioctl(master, TIOCPKT, &packets) < 0)
        return false;
    int slave = ioctl(vte_pty_get_fd(display), TIOCGPTPEER, O_NOCTTY | O_CLOEXEC | O_RDWR | O_NONBLOCK);
    if (slave < 0)
        return false;
    termios attributes{};
    if (tcgetattr(slave, &attributes) < 0) {
        close(slave);
        return false;
    }
    cfmakeraw(&attributes);
    if (tcsetattr(slave, TCSANOW, &attributes) < 0) {
        close(slave);
        return false;
    }
    vte_terminal_set_pty(term, display);
    g_object_set_data_full(G_OBJECT(term), key, new Bridge(term, overlay, g_steal_pointer(&child), slave),
                           [](gpointer p) { delete static_cast<Bridge *>(p); });
    return true;
}

void detach_media(VteTerminal *term) {
    g_object_set_data(G_OBJECT(term), key, nullptr);
}
VtePty *media_pty(VteTerminal *term) {
    auto *b = bridge(term);
    return b ? b->process : nullptr;
}
void start_media(VteTerminal *term, GPid shell) {
    if (auto *b = bridge(term))
        b->start(shell);
}
bool phone_screen_safe(VteTerminal *term) {
    auto *b = bridge(term);
    return b && b->monitor_phone && b->guard.safe();
}
size_t media_images(VteTerminal *term) {
    auto *b = bridge(term);
    return b ? b->canvas.count() : 0;
}
} // namespace temper
