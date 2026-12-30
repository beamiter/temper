#include "ssh_session.hpp"
#include "ui.hpp"
#include <algorithm>
#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>

namespace {
using temper::ssh_session::Target;
namespace fs = std::filesystem;
using namespace std::chrono_literals;
using Args = std::vector<std::string>;

std::string control_path(const Args &args) {
    for (const auto &arg : args) {
        if (arg.starts_with("ControlPath=")) {
            auto path = arg.substr(12);
            assert(path.ends_with("%C"));
            return path.substr(0, path.size() - 2) + std::string(40, 'a');
        }
    }
    return {};
}

// Executed by VTE in place of ssh. This test only binds a local UNIX socket
// in its own temporary directory. There is no connection, server or account.
int mock(const Args &args) {
    assert(args.back() == "mock.invalid");
    const auto path = control_path(args);
    if (std::ranges::find(args, "BatchMode=yes") != args.end()) {
        std::ofstream("second") << "ok";
        return 0;
    }
    std::ofstream("first") << "ok";
    if (fs::exists("failed-login"))
        return 255;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    assert(fd >= 0);
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    assert(!path.empty() && path.size() < sizeof(addr.sun_path));
    path.copy(addr.sun_path, path.size());
    assert(bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0);
    for (int i = 0; i < 500 && !fs::exists("release"); ++i)
        std::this_thread::sleep_for(10ms);
    close(fd);
    fs::remove(path);
    return 255;
}

bool until(const std::function<bool()> &f) {
    auto end = std::chrono::steady_clock::now() + 6s;
    while (!f() && std::chrono::steady_clock::now() < end) {
        while (g_main_context_iteration(nullptr, false)) {
        }
        std::this_thread::sleep_for(10ms);
    }
    return f();
}

void simulate(const Target &t, bool failed_login, bool cancel) {
    using namespace temper;
    fs::path cwd(t.runtime);
    for (auto file : {"first", "second", "failed-login", "release"})
        fs::remove(cwd / file);
    if (failed_login)
        std::ofstream(cwd / "failed-login") << "test";
    auto term = std::make_shared<Terminal>();
    auto *w = GTK_WINDOW(gtk_window_new());
    auto *pane = ui::column();
    gtk_window_set_child(w, pane);
    ui::add(pane, term->widget());
    gtk_window_present(w);
    bool clean = false;
    term->exited = [&](int status) {
        assert(status == 0);
        clean = true;
    };
    term->spawn(t.runtime, *t.arguments(), false);
    ssh_session::watch(t, t.runtime, term, pane, [] { return true; });
    auto *bar = gtk_widget_get_first_child(pane);
    auto *status = GTK_LABEL(gtk_widget_get_first_child(bar));
    auto *button = gtk_widget_get_last_child(bar);
    auto text = [&] { return std::string(gtk_label_get_text(status)); };
    if (failed_login) {
        assert(until([&] { return text().find("Reconnect stopped") != std::string::npos; }));
        assert(!clean && !fs::exists(cwd / "second"));
    } else {
        assert(until([&] { return text().find("Reconnect enabled") != std::string::npos; }));
        std::ofstream(cwd / "release") << "ok";
        assert(until([&] { return text().find("Reconnecting in") != std::string::npos; }));
        assert(!vte_terminal_get_input_enabled(term->vte));
        if (cancel) {
            g_signal_emit_by_name(button, "clicked");
            assert(text().find("cancelled") != std::string::npos);
            assert(!fs::exists(cwd / "second"));
        } else {
            assert(until([&] { return clean; }));
            assert(fs::exists(cwd / "second"));
            assert(vte_terminal_get_input_enabled(term->vte));
        }
    }
    gtk_window_destroy(w);
}
} // namespace

int main(int argc, char **argv) {
    if (argc > 1)
        return mock(Args(argv + 1, argv + argc));
    // Keep the mock XDG_RUNTIME_DIR short even when TMPDIR is a deep build
    // directory. A real OpenSSH control socket needs spare sun_path bytes.
    char temp[] = "/tmp/ts-XXXXXX";
    auto *tmp = g_mkdtemp(temp);
    assert(tmp);
    fs::path dir(tmp);
    auto binary = fs::read_symlink("/proc/self/exe").string();
    Target t{binary, "mock.invalid", "2222", dir.string()};
    assert(t.arguments() == Args({binary, "-p", "2222", "--", "mock.invalid"}));
    assert(!t.arguments(true));
    t.reconnect = true;
    assert(!t.arguments());
    t.multiplex = true;
    auto args = t.arguments();
    assert(args && std::ranges::find(*args, "ControlMaster=auto") != args->end());
    assert(std::ranges::find(*args, "ControlPersist=120") != args->end());
    assert(std::ranges::find(*args, "BatchMode=yes") == args->end());
    auto socket = control_path(*args);
    assert(!socket.empty() && socket == control_path(*t.arguments(true)));
    auto other = t;
    other.port = "22";
    assert(socket != control_path(*other.arguments()));
    other.address = "-oBad";
    assert(!other.arguments() && !other.arguments(true));
    other = t;
    other.port = "22 -F";
    assert(!other.arguments() && !other.arguments(true));
    auto folder = fs::path(socket).parent_path();
    assert(fs::is_directory(folder) && folder.parent_path() == dir);
    fs::permissions(folder, fs::perms::others_read, fs::perm_options::add);
    assert(!t.arguments() && !t.arguments(true));
    fs::remove(folder);
    fs::create_directory_symlink(dir, folder);
    assert(!t.arguments() && !t.arguments(true));
    fs::remove(folder);
    if (gtk_init_check()) {
        simulate(t, true, false);
        simulate(t, false, true);
        simulate(t, false, false);
    }
    fs::remove_all(dir);
}
