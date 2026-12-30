// In-process private fixture. No terminal, desktop or installed broker.
#include "phone_link.hpp"
#include <cassert>
#include <cerrno>
#include <cstring>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

using namespace std;
using temper::PhoneLink;

namespace {
string prefix(guint32 n) {
    n = GUINT32_TO_BE(n);
    return string(reinterpret_cast<const char *>(&n), 4);
}
string frame(const string &data) {
    return prefix(data.size()) + data;
}
constexpr auto list = R"({"op":"list"})";
constexpr auto write_request =
    R"({"op":"write","pane":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","generation":2,"input":{"kind":"text","text":"test","submit":false}})";
JsonObject *status(const char *name) {
    auto *reply = json_object_new();
    json_object_set_string_member(reply, "status", name);
    return reply;
}
struct Mock {
    int listener, peer = -1;
    string home, dir, path;
    explicit Mock(const char *mode = "on") {
        g_autofree auto *base = g_dir_make_tmp("temper-phone-XXXXXX", nullptr);
        assert(base);
        home = base;
        dir = home + "/jterm-remote-v1";
        path = dir + "/temper.sock";
        assert(g_setenv("XDG_RUNTIME_DIR", home.c_str(), true));
        assert(g_setenv("JTERM_REMOTE", mode, true));
        assert(mkdir(dir.c_str(), 0700) == 0);
        listener = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        assert(listener >= 0);
        sockaddr_un endpoint{};
        endpoint.sun_family = AF_UNIX;
        assert(path.size() < sizeof endpoint.sun_path);
        strcpy(endpoint.sun_path, path.c_str());
        assert(bind(listener, reinterpret_cast<sockaddr *>(&endpoint), sizeof endpoint) == 0);
        assert(chmod(path.c_str(), 0600) == 0);
        assert(listen(listener, 4) == 0);
    }
    ~Mock() {
        drop();
        close(listener);
        unlink(path.c_str());
        rmdir(dir.c_str());
        rmdir(home.c_str());
    }
    void drop() {
        if (peer >= 0)
            close(peer);
        peer = -1;
    }
    void open(PhoneLink &link) {
        assert(!link.connection());
        link.tick();
        peer = accept4(listener, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
        assert(peer >= 0 && link.connection() && !link.ended());
        quiet();
    }
    void quiet() {
        char byte;
        assert(recv(peer, &byte, 1, 0) < 0 && errno == EAGAIN);
    }
    void transmit(const string &data) {
        assert(send(peer, data.data(), data.size(), MSG_NOSIGNAL) == ssize_t(data.size()));
    }
    string read() {
        char buffer[4096];
        auto n = recv(peer, buffer, sizeof buffer, 0);
        assert(n > 0);
        return string(buffer, n);
    }
};

void opt_in() {
    Mock s;
    auto refuse = [&] {
        PhoneLink link([](JsonObject *) -> JsonObject * {
            assert(false);
            return nullptr;
        });
        link.tick();
        assert(!link.connection() && accept(s.listener, nullptr, nullptr) < 0 && errno == EAGAIN);
    };
    g_unsetenv("JTERM_REMOTE");
    refuse();
    g_setenv("JTERM_REMOTE", "off", true);
    refuse();
    g_setenv("JTERM_REMOTE", "on", true);
    for (const auto &path : {s.home, s.dir, s.path}) {
        assert(chmod(path.c_str(), 0755) == 0);
        refuse();
        assert(chmod(path.c_str(), 0700) == 0);
        auto saved = path + "-original";
        assert(rename(path.c_str(), saved.c_str()) == 0);
        assert(symlink(saved.c_str(), path.c_str()) == 0);
        refuse();
        assert(unlink(path.c_str()) == 0);
        assert(rename(saved.c_str(), path.c_str()) == 0);
    }
    g_setenv("XDG_RUNTIME_DIR", "relative", true);
    refuse();
}
void framing() {
    Mock s("read");
    int calls = 0;
    PhoneLink link([&](JsonObject *request) {
        ++calls;
        assert(string(json_object_get_string_member(request, "op")) == "list");
        return status("gone");
    });
    s.open(link);
    auto data = frame(list);
    for (char c : data) {
        s.transmit(string(1, c));
        link.tick();
    }
    assert(calls == 1 && s.read() == frame(R"({"status":"gone"})"));
    s.transmit(frame(write_request) + data);
    link.tick();
    assert(calls == 1 && s.read() == frame(R"({"status":"read_only"})"));
    s.quiet();
    link.tick();
    assert(calls == 2 && s.read() == frame(R"({"status":"gone"})"));
    s.transmit(frame(string(list) + string(16 * 1024 - strlen(list), ' ')));
    link.tick();
    assert(calls == 3 && s.read() == frame(R"({"status":"gone"})"));
}
void invalid() {
    for (auto &data :
         {prefix(0), prefix(16385), frame("[]"), frame("{"), frame("{}{}"),
          frame(R"({"op":"list","op":"read"})"), frame(R"({"op":"list","\u006fp":"list"})"),
          frame(R"({"op":"write","input":{"kind":"text","kind":"key"}})"),
          frame(R"({"op":"write","input":{"kind":{"deep":true}}})"), frame(R"({"op":"list\u0000"})"),
          frame(R"({"op":"write","generation":01})"), frame(R"({"op":"write","generation":4294967296})"),
          frame(R"({"op":"write","generation":1e3})"), frame(R"({"op":"list\ud800"})"),
          frame(string(list) + '\0'), frame("{\"op\":\"list\xff\"}"), frame(R"({"op":"list",})"),
          frame(R"({"op":"list"} // comment)"), frame(R"({"op":"list\x00"})")}) {
        Mock s;
        int calls = 0;
        PhoneLink link([&](JsonObject *) {
            ++calls;
            return status("invalid");
        });
        s.open(link);
        s.transmit(data);
        link.tick();
        assert(!link.connection() && !calls);
    }
}
void large_reply() {
    Mock s;
    int calls = 0;
    const string value(512 * 1024 - strlen(R"({"status":""})"), 'x');
    PhoneLink link([&](JsonObject *) {
        ++calls;
        return status(value.c_str());
    });
    s.open(link);
    s.transmit(frame(list));
    link.tick();
    string received;
    while (received.size() < 512 * 1024 + 4) {
        received += s.read();
        link.tick();
    }
    assert(calls == 1 && received == frame(R"({"status":")" + value + R"("})"));
    s.quiet();
}
void reconnect() {
    Mock s;
    int calls = 0;
    PhoneLink link([&](JsonObject *request) {
        ++calls;
        assert(string(json_object_get_string_member(request, "op")) == "write");
        return status(string(480 * 1024, 'x').c_str());
    });
    s.open(link);
    auto id = link.connection();
    s.transmit(frame(write_request) + frame(write_request));
    link.tick();
    assert(calls == 1 && link.connection() == id);
    // Break the stream during a large reply. Neither the unfinished reply
    // nor the next queued write is allowed onto the new connection.
    s.drop();
    link.tick();
    assert(!link.connection() && link.ended() && calls == 1);
    g_usleep(2010000);
    s.open(link);
    assert(link.connection() != id && calls == 1);
    s.transmit(frame(write_request).substr(0, 9));
    link.tick();
    s.drop();
    link.tick();
    assert(!link.connection() && link.ended() && calls == 1);
}
void bounds() {
    Mock s;
    int calls = 0;
    PhoneLink link([&](JsonObject *) {
        ++calls;
        return status(string(512 * 1024, 'x').c_str());
    });
    s.open(link);
    s.transmit(frame(R"({"op":"read","known":"\\u0000"})"));
    link.tick();
    assert(calls == 1 && !link.connection());
}
} // namespace
int main() {
    opt_in();
    framing();
    invalid();
    large_reply();
    reconnect();
    bounds();
}
