#include "ssh_session.hpp"
#include "sftp.hpp"
#include "ui.hpp"
#include <algorithm>
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

namespace temper::ssh_session {
namespace {
using namespace ui;
using std::string;
using std::to_string;
constexpr unsigned max_reconnects = 3;
constexpr size_t hash_length = 40; // OpenSSH %C

// Keep aliases separate even when two names currently resolve to the same
// machine. OpenSSH expands %C using its own effective host, port and user.
string prefix(const Target &target) {
    auto identity = target.address + "\n" + target.port;
    return take(g_compute_checksum_for_string(G_CHECKSUM_SHA256, identity.c_str(), -1)).substr(0, 16) + "-";
}

bool private_directory(const string &path) {
    struct stat st{};
    return !lstat(path.c_str(), &st) && S_ISDIR(st.st_mode) && st.st_uid == geteuid() && !(st.st_mode & 0077);
}

string control_directory(const Target &target, bool create) {
    auto &base = target.runtime;
    // -o values have OpenSSH's own token expansion and quoting rules.
    if (!base.starts_with('/') ||
        !std::ranges::all_of(base,
                             [](unsigned char c) {
                                 return g_ascii_isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.';
                             }) ||
        !private_directory(base))
        return {};
    auto dir = base + "/temper-ssh";
    // Allow room for the random suffix used while publishing a new socket.
    if (dir.size() + 1 + prefix(target).size() + hash_length + 17 >= sizeof(sockaddr_un::sun_path))
        return {};
    if (create && mkdir(dir.c_str(), 0700) < 0 && errno != EEXIST)
        return {};
    if (!private_directory(dir))
        return {};
    return dir;
}

struct Socket {
    string path;
    dev_t device{};
    ino_t inode{};

    bool disappeared() const {
        struct stat st{};
        if (lstat(path.c_str(), &st))
            return errno == ENOENT;
        return S_ISSOCK(st.st_mode) && st.st_uid == geteuid() && (device != st.st_dev || inode != st.st_ino);
    }
};

// Never interpret terminal text as proof of login. A shared master creates
// its private socket only after authentication. Ambiguous matches disable
// automatic retry; the ordinary interactive OpenSSH session is unaffected.
std::optional<Socket> master(const Target &target) {
    const auto dir = control_directory(target, false);
    if (dir.empty())
        return {};
    DIR *raw = opendir(dir.c_str());
    if (!raw)
        return {};
    std::unique_ptr<DIR, void (*)(DIR *)> guard(raw, [](DIR *p) { closedir(p); });
    std::optional<Socket> found;
    auto expected = prefix(target);
    int count = 0;
    while (auto *item = readdir(raw)) {
        if (++count > 1024)
            return {};
        std::string_view name(item->d_name);
        if (!name.starts_with(expected) || name.size() != expected.size() + hash_length ||
            !std::ranges::all_of(name.substr(expected.size()),
                                 [](unsigned char c) { return g_ascii_isxdigit(c); }))
            continue;
        struct stat st{};
        if (found || fstatat(dirfd(raw), item->d_name, &st, AT_SYMLINK_NOFOLLOW) || !S_ISSOCK(st.st_mode) ||
            st.st_uid != geteuid())
            return {};
        found = Socket{dir + "/" + item->d_name, st.st_dev, st.st_ino};
    }
    return found;
}

struct Connection : std::enable_shared_from_this<Connection> {
    Target target;
    string cwd;
    std::weak_ptr<Terminal> terminal;
    std::function<bool()> attached;
    std::function<void(int)> finish;
    GtkWidget *status{}, *cancel{};
    std::optional<Socket> socket;
    unsigned attempts = 0, generation = 0, remaining = 0;
    bool stopped = false;

    // Timers do not own a pane. A close, a replacement, or an intervening
    // child exit invalidates all callbacks scheduled by this generation.
    void delay(void (Connection::*fn)(), unsigned ms) {
        later(
            [weak = weak_from_this(), epoch = generation, fn] {
                if (auto c = weak.lock(); c && c->generation == epoch && c->attached())
                    ((*c).*fn)();
            },
            ms);
    }

    void message(const string &text) { gtk_label_set_text(GTK_LABEL(status), text.c_str()); }

    void observe() {
        auto t = terminal.lock();
        if (!t || !attached())
            return;
        if (t->alive() && (socket = master(target))) {
            message("SSH  ·  Shared connection  ·  Reconnect enabled");
            return;
        }
        // Limit startup polling, including the spawn-error path.
        if (remaining-- > 0)
            delay(&Connection::observe, 400);
        else
            message("SSH  ·  No shared connection detected. Reconnect inactive.");
    }

    void stop(const string &reason) {
        ++generation;
        stopped = true;
        message(reason);
        gtk_button_set_label(GTK_BUTTON(cancel), "Close");
        visible(cancel, true);
    }

    void countdown() {
        auto t = terminal.lock();
        if (!t || !attached() || t->alive())
            return;
        if (remaining) {
            message("SSH disconnected  ·  Reconnecting in " + to_string(remaining) + " s  ·  " +
                    to_string(attempts) + "/" + to_string(max_reconnects));
            --remaining;
            delay(&Connection::countdown, 1000);
            return;
        }
        // A normal remote 'exit 255' leaves the persistent master alive.
        // Don't replace a deliberately closed session or retry an initial
        // login failure, even though both can return OpenSSH's error code.
        if (!socket || !socket->disappeared()) {
            stop("SSH ended. No shared transport loss detected.");
            return;
        }
        auto args = target.arguments(true);
        if (!args) {
            stop("SSH reconnect stopped. Check the connection settings.");
            return;
        }
        socket.reset();
        visible(cancel, false);
        message("SSH  ·  Opening a new session…");
        // The previous child-exited callback has returned. VTE creates a
        // fresh PTY for the same widget; no previous input is played back.
        vte_terminal_reset(t->vte, true, false);
        vte_terminal_set_input_enabled(t->vte, true);
        t->spawn(cwd, std::move(*args), false);
        remaining = 150;
        delay(&Connection::observe, 400);
    }

    void exited(int status_code) {
        ++generation;
        if (!attached())
            return;
        if (!WIFEXITED(status_code) || WEXITSTATUS(status_code) != 255)
            return finish(status_code);
        if (auto t = terminal.lock())
            vte_terminal_set_input_enabled(t->vte, false);
        if (!socket) {
            stop("SSH failed before a shared connection was confirmed. Reconnect stopped.");
            return;
        }
        if (attempts >= max_reconnects) {
            stop("SSH disconnected. Reconnect limit reached.");
            return;
        }
        remaining = 1u << ++attempts;
        visible(cancel, true);
        countdown();
    }
};
} // namespace

std::optional<std::vector<string>> Target::arguments(bool retry) const {
    if (!executable.starts_with('/') || executable.find('\0') != string::npos || port.size() > 5 ||
        !sftp::root_uri(address, port) || (reconnect && !multiplex) || (retry && !reconnect))
        return {};
    std::vector<string> args{executable};
    if (multiplex) {
        auto dir = control_directory(*this, !retry);
        if (dir.empty())
            return {};
        args.insert(args.end(), {"-o", "ControlMaster=auto", "-o", "ControlPersist=120", "-o",
                                 "ControlPath=" + dir + "/" + prefix(*this) + "%C"});
    }
    if (retry) {
        // Only TCP connect attempts repeat. A failed authentication never
        // starts another automatic login or a password prompt.
        args.insert(args.end(),
                    {"-o", "BatchMode=yes", "-o", "ConnectTimeout=10", "-o", "ConnectionAttempts=3"});
    }
    if (!port.empty())
        args.insert(args.end(), {"-p", port});
    args.insert(args.end(), {"--", address});
    return args;
}

void watch(const Target &target, const string &cwd, const std::shared_ptr<Terminal> &terminal,
           GtkWidget *pane, std::function<bool()> attached) {
    if (!target.reconnect || !target.multiplex)
        return;
    auto c = std::make_shared<Connection>();
    c->target = target;
    c->cwd = cwd;
    c->terminal = terminal;
    c->attached = std::move(attached);
    c->finish = std::move(terminal->exited);
    terminal->exited = [c](int status) { c->exited(status); };
    auto *bar = styled(row(6), "navigation");
    gtk_box_prepend(GTK_BOX(pane), bar);
    c->status = add(bar, expand(label("SSH  ·  Connecting…", "caption")));
    c->cancel = add(bar, button("Cancel reconnect", [weak = std::weak_ptr(c)] {
                        if (auto c = weak.lock(); c && c->attached()) {
                            if (c->stopped)
                                c->finish(0);
                            else
                                c->stop("Automatic reconnect cancelled");
                        }
                    }));
    visible(c->cancel, false);
    c->remaining = 150;
    c->delay(&Connection::observe, 400);
}
} // namespace temper::ssh_session
