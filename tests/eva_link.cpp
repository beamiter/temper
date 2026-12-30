// All traffic is confined to this test's private local mock. No graphical
// session or pre-existing coordinator is required.
#include "eva_link.hpp"
#include <cassert>
#include <cerrno>
#include <cstring>
#include <json-glib/json-glib.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

using namespace temper;
using namespace std;

namespace {
string frame(const string &data) {
    auto len = GUINT32_TO_BE(guint32(data.size()));
    return string(reinterpret_cast<const char *>(&len), 4) + data;
}
string value(JsonObject *obj, const char *key) {
    return json_object_get_string_member(obj, key);
}
struct Mock {
    int listener, peer = -1;
    string dir, path, host, buffer, boot;
    uint64_t seq = 0;
    Mock() {
        g_autofree char *name = g_dir_make_tmp("temper-eva-XXXXXX", nullptr);
        assert(name);
        dir = name;
        path = dir + "/eva.sock";
        listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        assert(listener >= 0);
        sockaddr_un endpoint{};
        endpoint.sun_family = AF_UNIX;
        assert(path.size() < sizeof(endpoint.sun_path));
        strcpy(endpoint.sun_path, path.c_str());
        assert(bind(listener, reinterpret_cast<sockaddr *>(&endpoint), sizeof endpoint) == 0);
        assert(chmod(path.c_str(), 0600) == 0);
        assert(listen(listener, 3) == 0);
    }
    ~Mock() {
        drop();
        close(listener);
        unlink(path.c_str());
        rmdir(dir.c_str());
    }
    void drop() {
        if (peer >= 0)
            close(peer);
        peer = -1;
        buffer.clear();
        seq = 0;
    }
    void hello(EvaLink &link) {
        link.tick();
        peer = accept4(listener, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        assert(peer >= 0 && !link.ready());
        g_autoptr(JsonObject) msg = next("hello");
        auto *h = json_object_get_object_member(msg, "host");
        assert(value(h, "id") == host && value(h, "surface_id") == "eva-overlay");
        assert(value(h, "retirement") == "native_presented");
        assert(json_object_get_int_member(h, "incarnation") == 1);
        quiet();
    }
    void transmit(const string &data) {
        assert(send(peer, data.data(), data.size(), MSG_NOSIGNAL) == ssize_t(data.size()));
    }
    void reply(EvaLink &link, const string &data) {
        transmit(frame(data));
        link.tick();
    }
    void accept_host(EvaLink &link, string next_boot = "boot") {
        hello(link);
        boot = std::move(next_boot);
        auto wire = frame("{\"type\":\"accepted\",\"boot_id\":\"" + boot +
                          "\",\"session_id\":\"test-sid\",\"companion_id\":\"eva\"}");
        transmit(wire.substr(0, 3));
        link.tick();
        assert(!link.ready());
        transmit(wire.substr(3));
        link.tick();
        assert(link.ready() && !link.authorized());
    }
    string token(int epoch = 1, const string &who = "") const {
        return "{\"host_id\":\"" + (who.empty() ? host : who) +
               "\",\"incarnation\":1,\"epoch\":" + to_string(epoch) +
               ",\"surface_id\":\"eva-overlay\",\"companion_id\":\"eva\",\"boot_id\":\"" + boot + "\"}";
    }
    void grant(EvaLink &link, const string &token, int rev = 3) {
        reply(link, "{\"type\":\"grant\",\"revision\":" + to_string(rev) + ",\"token\":" + token + "}");
    }
    void quiet() {
        char c;
        assert(buffer.empty() && recv(peer, &c, 1, 0) < 0 && errno == EAGAIN);
    }
    JsonObject *next(const string &type) {
        char chunk[2048];
        auto read_more = [&] {
            auto n = recv(peer, chunk, sizeof(chunk), 0);
            assert(n > 0);
            buffer.append(chunk, n);
        };
        while (buffer.size() < 4)
            read_more();
        guint32 len{};
        memcpy(&len, buffer.data(), 4);
        auto n = GUINT32_FROM_BE(len);
        assert(n && n <= 65536);
        while (buffer.size() < 4 + n)
            read_more();
        g_autoptr(JsonParser) parser = json_parser_new();
        assert(json_parser_load_from_data(parser, buffer.data() + 4, n, nullptr));
        buffer.erase(0, 4 + n);
        auto *env = json_node_get_object(json_parser_get_root(parser));
        assert(json_object_get_size(env) == 7 && value(env, "session_id") == "test-sid");
        assert(json_object_get_int_member(env, "protocol_version") == 1);
        assert(value(env, "boot_id") == (type == "hello" ? "" : boot));
        if (host.empty())
            host = value(env, "source_id");
        assert(host.starts_with("temper-") && value(env, "source_id") == host);
        assert(uint64_t(json_object_get_int_member(env, "source_seq")) == ++seq);
        assert(value(env, "event_id") == host + "-1-" + to_string(seq));
        auto *body = json_object_get_object_member(env, "body");
        assert(value(body, "type") == type);
        return json_object_ref(body);
    }
};
void credentials() {
    Mock server;
    auto refused = [&](string path, string session) {
        EvaLink link(std::move(path), std::move(session));
        link.tick();
        assert(!link.ready() && !link.authorized());
        assert(accept(server.listener, nullptr, nullptr) < 0 && errno == EAGAIN);
        link.withdraw();
        assert(link.cleared_to_close());
    };
    refused(server.path, "");
    refused(server.path, "test session");
    assert(chmod(server.path.c_str(), 0666) == 0);
    refused(server.path, "test-sid");
    assert(chmod(server.path.c_str(), 0600) == 0);
    assert(chmod(server.dir.c_str(), 0755) == 0);
    refused(server.path, "test-sid");
    assert(chmod(server.dir.c_str(), 0700) == 0);
    auto alias = server.dir + "/alias";
    assert(symlink(server.path.c_str(), alias.c_str()) == 0);
    refused(alias, "test-sid");
    assert(unlink(alias.c_str()) == 0);
}

void negotiation() {
    Mock s;
    EvaLink link(s.path, "test-sid");
    EvaRect viewport{0, 0, 640, 480}, candidate{500, 60, 90, 120};
    link.geometry(viewport, {candidate}, {});
    link.focus(false);
    link.focus(true);
    link.input(false, false);
    link.recall(); // Never replay commands sent before admission.
    s.accept_host(link);
    g_autoptr(JsonObject) geometry = s.next("geometry");
    assert(json_array_get_length(json_object_get_array_member(geometry, "candidates")) == 1);
    assert(json_object_get_int_member(geometry, "revision") == 1);
    g_autoptr(JsonObject) focus = s.next("focus");
    assert(json_object_get_boolean_member(focus, "focused"));
    json_object_unref(s.next("input"));
    link.geometry(viewport, {candidate}, {});
    link.tick();
    s.quiet();
    link.geometry(viewport, {candidate}, vector<EvaRect>(65, candidate));
    link.tick();
    g_autoptr(JsonObject) empty = s.next("geometry");
    assert(!json_array_get_length(json_object_get_array_member(empty, "candidates")));
    link.geometry(viewport, {candidate}, {});
    link.presence("hidden");
    link.appearance("fox", "full");
    link.recall();
    link.tick();
    for (auto type : {"presence", "appearance", "geometry", "recall"})
        json_object_unref(s.next(type));
    assert(link.skin() == "cat" && link.motion() == "static");
    s.transmit(frame(R"({"type":"appearance","skin":"fox","motion":"full"})") +
               frame(R"({"type":"comfort","quiet":true,"night":false})"));
    link.tick();
    assert(link.skin() == "fox" && link.motion() == "calm");
    s.reply(link, R"({"type":"prepare","epoch":1})");
    g_autoptr(JsonObject) prepared = s.next("prepared");
    assert(json_object_get_int_member(prepared, "epoch") == 1);
    auto token = s.token();
    s.reply(link, "{\"type\":\"snapshot\",\"revision\":3,\"token\":" + token +
                      R"(,"mode":"follow_me","pose":"idle","recovery_blocked":false})");
    assert(!link.authorized());
    s.grant(link, s.token(1, "different"));
    s.grant(link, token, 2);
    assert(!link.authorized());
    s.grant(link, token);
    assert(link.authorized());
    s.reply(link, "{\"type\":\"snapshot\",\"revision\":4,\"token\":" + token +
                      R"(,"mode":"stay_here","pose":"look_at","recovery_blocked":false})");
    assert(link.mode() == "stay_here" && link.pose() == "look_at");
    auto key = link.key();
    link.presented("invalid");
    link.presented(key);
    link.presented(key);
    link.tick();
    json_object_unref(s.next("presented"));
    s.quiet();

    s.reply(link, "{\"type\":\"revoke\",\"token\":" + s.token(2) + "}");
    assert(link.authorized());
    link.withdraw();
    assert(!link.cleared_to_close() && !link.authorized());
    json_object_unref(s.next("withdraw"));
    s.reply(link, "{\"type\":\"revoke\",\"token\":" + token + "}");
    auto pending = link.pending_key();
    assert(link.retiring() && !pending.empty());
    s.reply(link, "{\"type\":\"retirement_accepted\",\"token\":" + token + "}");
    link.retired("stale", 4);
    link.retired(pending, 0);
    link.tick();
    s.quiet();
    assert(link.retiring() && !link.cleared_to_close());
    link.retired(pending, 5);
    link.retired(pending, 6);
    link.tick();
    g_autoptr(JsonObject) retired = s.next("retired");
    assert(json_object_get_int_member(retired, "presentation_serial") == 5);
    s.quiet();
    s.reply(link, "{\"type\":\"retirement_accepted\",\"token\":" + s.token(2) + "}");
    assert(link.retiring());
    s.reply(link, "{\"type\":\"retirement_accepted\",\"token\":" + token + "}");
    assert(!link.retiring() && !link.cleared_to_close());
    s.reply(link, R"({"type":"withdrawal_accepted","host_id":"other","incarnation":1})");
    assert(!link.cleared_to_close());
    s.reply(link, "{\"type\":\"withdrawal_accepted\",\"host_id\":\"" + s.host + "\",\"incarnation\":1}");
    assert(link.cleared_to_close());
}
void reconnect() {
    Mock s;
    EvaLink link(s.path, "test-sid");
    s.accept_host(link);
    auto old = s.token();
    s.grant(link, old);
    assert(link.authorized());
    auto old_key = link.key();
    s.drop();
    link.tick();
    assert(!link.ready() && !link.authorized() && link.retiring() && link.pending_key().empty());
    g_usleep(1010000);
    s.accept_host(link, "restarted");
    auto key = link.pending_key();
    assert(!key.empty() && key != old_key);
    link.retired(old_key, 7);
    s.grant(link, s.token());
    assert(!link.authorized());
    s.quiet();
    link.retired(key, 8);
    link.tick();
    g_autoptr(JsonObject) retired = s.next("retired");
    assert(value(json_object_get_object_member(retired, "token"), "boot_id") == "boot");
    s.reply(link, "{\"type\":\"retirement_accepted\",\"token\":" + old + "}");
    s.grant(link, old);
    assert(!link.authorized());
    s.grant(link, s.token(1));
    assert(link.authorized());
    s.reply(link, "{\"type\":\"revoke\",\"token\":" + s.token(1) + "}");
    link.retired(link.pending_key(), 9);
    link.tick();
    json_object_unref(s.next("retired"));
    s.reply(link, "{\"type\":\"retirement_accepted\",\"token\":" + s.token(1) + "}");
    s.grant(link, s.token(1), 5);
    assert(!link.authorized());
}
void invalid_handshakes() {
    for (
        auto wire :
        {frame(R"({"type":"accepted","boot_id":"b","session_id":"wrong","companion_id":"eva"})"),
         frame(
             R"({"type":"accepted","boot_id":"b","boot_id":"b","session_id":"test-sid","companion_id":"eva"})"),
         frame(R"({"type":"grant"})"), frame("{"), string("\0\1\0\1", 4)}) {
        Mock s;
        EvaLink link(s.path, "test-sid");
        s.hello(link);
        s.transmit(wire);
        link.tick();
        assert(!link.ready() && !link.authorized());
    }
}
} // namespace
int main() {
    credentials();
    negotiation();
    reconnect();
    invalid_handshakes();
}
