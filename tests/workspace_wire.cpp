#include "workspace_wire.hpp"
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <glib.h>
#include <iomanip>
#include <poll.h>
#include <sstream>
#include <stdexcept>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>

namespace {
using namespace std;
namespace fs = std::filesystem;
using temper::workspace::request;
constexpr size_t limit = 12 * 1024 * 1024;
const string mission = R"({"ReadMission":{"id":"private-ID"}})";
const string reviewed =
    R"({"ReadReviewedContext":{"id":"jterm:task:v1:[\"x\"]","expected_revision":18446744073709551615,"expected_cwd":"/项目","expected_mission":"a","expected_mission_revision":4,"expected_incarnation":"b"}})";
const string history =
    R"({"Search":{"request":{"query":"body:\"复核\"","conversation":null,"before":null,"limit":30,"include_archived":false}}})";
const string document =
    R"({"ReadSearchDocument":{"conversation":"jterm:task:v1:[\"x\"]","event_id":"external:1","revision":"v1"}})";
atomic_bool stop{false};

void rejected(const string &command, string expected = {}) {
    try {
        request(command, stop);
        assert(false);
    } catch (const runtime_error &error) {
        string info = error.what();
        assert(!info.empty() && info.find("private-ID") == string::npos &&
               info.find(expected) != string::npos);
    }
}

// Reproduce the host's temp_dir convention independently of the client.
fs::path runtime(const fs::path &state) {
    if (state.native().size() < 70)
        return state / "run";
    uint64_t a = 0xcbf29ce484222325, b = 0x84222325cbf29ce4;
    for (unsigned char c : state.native()) {
        a ^= c;
        a *= 1099511628211;
        b ^= c;
        b = ((b << 7) | (b >> 57)) * 0x9e3779b185ebca87;
    }
    ostringstream name;
    name << "jterm-session-" << geteuid() << "-" << hex << setfill('0') << setw(16) << a << setw(16) << b;
    auto *tmp = getenv("TMPDIR");
    return fs::path(tmp ? tmp : "/tmp") / name.str();
}

struct Host {
    int fd;
    fs::path run;
    explicit Host(const fs::path &state) : run(runtime(state)) {
        fs::create_directories(state);
        // Never use an existing runtime directory for a test host.
        assert(fs::create_directory(run));
        assert(fs::create_directory(run / "leases"));
        fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        assert(fd >= 0);
        int base = open(run.c_str(), O_DIRECTORY | O_CLOEXEC | O_RDONLY);
        assert(base >= 0);
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        snprintf(addr.sun_path, sizeof addr.sun_path, "/proc/self/fd/%d/host.sock", base);
        assert(!bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr));
        close(base);
        assert(!chmod((run / "host.sock").c_str(), 0600));
        assert(!listen(fd, 4));
    }
    ~Host() {
        close(fd);
        fs::remove(run / "host.sock");
        fs::remove(run / "leases");
        fs::remove(run);
    }
    void untouched() {
        pollfd p{fd, POLLIN, 0};
        assert(!poll(&p, 1, 0));
    }
    void exchange(const string &command, const string &reply, const string &error = {}) const {
        jthread worker([&] {
            pollfd p{fd, POLLIN, 0};
            assert(poll(&p, 1, 3000) == 1);
            int peer = accept4(fd, nullptr, nullptr, SOCK_CLOEXEC);
            assert(peer >= 0);
            string received;
            char chunk[16384];
            while (!received.ends_with('\n')) {
                auto n = recv(peer, chunk, sizeof chunk, 0);
                assert(n > 0);
                received.append(chunk, n);
            }
            auto normalized = command;
            for (auto &c : normalized)
                if (c == '\n' || c == '\r')
                    c = ' ';
            assert(received == R"({"Command":{"version":2,"command":)" + normalized + "}}\n");
            if (error == "cancelled" || error == "timed out") {
                if (error == "cancelled") {
                    this_thread::sleep_for(70ms);
                    stop = true;
                }
                pollfd input{peer, POLLIN, 0};
                assert(poll(&input, 1, error == "cancelled" ? 1000 : 12000) == 1);
                assert(recv(peer, chunk, sizeof chunk, 0) == 0);
            } else {
                for (size_t sent = 0; sent < reply.size();) {
                    auto n = send(peer, reply.data() + sent,
                                  min<size_t>(sent ? 65536 : 2, reply.size() - sent), MSG_NOSIGNAL);
                    if (n <= 0) {
                        assert(!error.empty());
                        break;
                    }
                    sent += n;
                }
            }
            close(peer);
        });
        if (!error.empty())
            rejected(command, error);
        else
            assert(request(command, stop) == reply.substr(0, reply.find('\n')));
        worker.join();
        stop = false;
    }
};

void exercise(const fs::path &base) {
    auto home = base / "home", xdg = base / "state", state = base / "short";
    setenv("HOME", home.c_str(), 1);
    setenv("XDG_STATE_HOME", xdg.c_str(), 1);
    setenv("TMPDIR", base.c_str(), 1);
    setenv("JTERM_WORKSPACE_STATE_DIR", state.c_str(), 1);
    rejected(mission, "private");
    assert(!fs::exists(state) && !fs::exists(home) && !fs::exists(xdg));
    Host host(state);
    stop = true;
    rejected(mission, "cancelled");
    stop = false;
    for (auto input :
         {"null", "{}", "[]", R"("Refresh")", R"({"MissionList":{}})", R"("MissionList" "Refresh")",
          R"({"Unknown":{"id":"private-ID"}})", R"({"SaveContext":{"id":"private-ID"}})",
          R"({"ReadMission":null})", R"({"ReadMission":{"id":2}})", R"({"ReadMission":{"id":"a","v":0}})",
          R"({"InspectNative":{"id":"first","id":"second"}})",
          R"({"ReadContext":{"id":"x"},"ReadMission":{"id":"y"}})", R"({"ReadReviewedContext":{"id":"x"}})",
          R"({"ReadContext":{"id":"\u0000"}})"})
        rejected(input, "Invalid");
    for (auto number : {"0", "-4", "2.1", "true", "null", "\"1\"", "18446744073709551616"})
        rejected(string(reviewed).replace(reviewed.find("1844"), 20, number), "Invalid");
    auto invalid_field = [](string command, const string &key, const string &value) {
        auto pos = command.find(key);
        assert(pos != string::npos);
        rejected(command.replace(pos, key.size(), value), "Invalid");
    };
    for (auto v : {"-1", "0", "true", "1.5", "\"1\"", "9223372036854775807", "18446744073709551616"})
        invalid_field(history, R"("before":null)", R"("before":)" + string(v));
    for (auto v : {"0", "101", "-1", "3.0", "null", "false", "\"10\""})
        invalid_field(history, "30", v);
    for (auto v : {"null", "\"true\"", "0", "false,\"other\":0"})
        invalid_field(history, "false", v);
    invalid_field(history, "null", "\"\"");
    invalid_field(history, "null", "false");
    invalid_field(history, R"(body:\"复核\")", "   ");
    invalid_field(history, R"(body:\"复核\")", string(4097, 'x'));
    invalid_field(history, "复核", R"(\u202E)");
    invalid_field(history, "request", "extra");
    invalid_field(history, "Search", "IndexText");
    invalid_field(history, "30", R"(1,"limit":2)");
    invalid_field(document, R"("v1")", "\"" + string(257, 'v') + "\"");
    invalid_field(document, "external:1", string(513, 'e'));
    invalid_field(document, R"("revision":"v1")", R"("revision":2)");
    invalid_field(document, R"("revision":"v1")", R"("revision":"")");
    invalid_field(document, R"("revision":"v1")", R"("revision":"r","write":true)");
    invalid_field(document, R"("revision":"v1")", R"("other":"v1")");
    invalid_field(document, "external:1", R"(unsafe\nid)");
    rejected(mission + "\n" + mission);
    rejected(string(limit, 'a'));
    for (auto path : {state, host.run, host.run / "leases", host.run / "host.sock"}) {
        auto original = fs::status(path).permissions();
        fs::permissions(path, fs::perms::others_read, fs::perm_options::add);
        rejected(mission, "private");
        fs::permissions(path, original);
        auto saved = path.string() + ".real";
        fs::rename(path, saved);
        fs::create_symlink(saved, path);
        rejected(mission, "private");
        fs::remove(path);
        fs::rename(saved, path);
    }
    host.untouched();
    host.exchange(R"("MissionList")", R"({"Reply":{"Ok":{"Missions":{"missions":[]}}}})"
                                      "\n");
    host.exchange(mission, R"({"Reply":{"Ok":{"Mission":{}}}})"
                           "\n");
    host.exchange("{\r\n\"InspectNative\":{\"id\":\"task:1\"}}", R"({"Reply":{"Err":"not found"}})"
                                                                 "\n");
    host.exchange(R"({"ReadContext":{"id":"x"}})", "{\"Reply\":{\"Ok\":\"文本\"}}\nsecond\n");
    host.exchange(history, "{}\n");
    host.exchange(
        R"({"Search":{"request":{"query":"x","conversation":"jterm:api:x","before":42,"limit":100,"include_archived":true}}})",
        "{}\n");
    host.exchange(document, "{}\n");
    host.exchange(history, "", "cancelled");
    host.exchange(reviewed, "{\"Reply\": {\"Ok\":{}}}\n");
    host.exchange(mission, "{\"Reply\":", "disconnected");
    host.exchange(mission, "\n", "Invalid");
    host.exchange(mission, string("a\0b\n", 4), "Invalid");
    host.exchange(mission, "\xff\n", "Invalid");
    host.exchange(mission, "\"" + string(limit - 3, 'b') + "\"\n");
    host.exchange(mission, string(limit, 'a') + "\n", "12 MiB");
    host.exchange(mission, "", "cancelled");
    if (getenv("TEMPER_TEST_WORKSPACE_TIMEOUT"))
        host.exchange(mission, "", "timed out");
    auto long_path = base / ("项目" + string(120, 'a'));
    setenv("JTERM_WORKSPACE_STATE_DIR", long_path.c_str(), 1);
    Host large(long_path);
    large.exchange(mission, "{}\n");
    unsetenv("JTERM_WORKSPACE_STATE_DIR");
    setenv("XDG_STATE_HOME", (xdg.string() + "/").c_str(), 1);
    Host second(xdg / "jterm/agent-workspace");
    second.exchange(mission, "{}\n");
    unsetenv("XDG_STATE_HOME");
    Host last(home / ".local/state/jterm/agent-workspace");
    last.exchange(mission, "{}\n");
    // Unix falls back to /tmp for hashed runtime paths without TMPDIR.
    unsetenv("TMPDIR");
    auto fallback = base / string(80, 's');
    setenv("JTERM_WORKSPACE_STATE_DIR", fallback.c_str(), 1);
    Host default_tmp(fallback);
    default_tmp.exchange(mission, "{}\n");
    unsetenv("JTERM_WORKSPACE_STATE_DIR");
    unsetenv("HOME");
    rejected(mission, "private");
}
} // namespace
int main() {
    umask(0077);
    g_autofree char *tmp = g_dir_make_tmp("temper-wire-XXXXXX", nullptr);
    assert(tmp);
    auto root = fs::canonical(tmp);
    exercise(root);
    fs::remove_all(root);
}
