#include "workspace_wire.hpp"
#include "bounded_json.hpp"
#include "workspace_text.hpp"
#include <algorithm>
#include <bit>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <fcntl.h>
#include <poll.h>
#include <stdexcept>
#include <string_view>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <utility>

namespace temper::workspace {
namespace {
using namespace std;
constexpr size_t limit = 12 * 1024 * 1024; // Including the LF.
constexpr auto unavailable = "A private local Workspace host is not available.";
constexpr auto invalid = "Invalid read-only Workspace request.";
constexpr auto disconnected = "Workspace disconnected before the frame was complete.";

void require(bool ok, const char *reason = unavailable) {
    if (!ok)
        throw runtime_error(reason);
}

string encode(const string &command) {
    constexpr string_view prefix = R"({"Command":{"version":2,"command":)";
    constexpr string_view suffix = "}}\n";
    require(command.size() <= limit - prefix.size() - suffix.size(), invalid);
    // The list query is a unit variant. Do not accept arbitrary string commands.
    if (command == R"("MissionList")")
        return string(prefix) + command + string(suffix);
    auto parser = parse_bounded_object(command);
    auto *root = json_node_get_object(json_parser_get_root(parser.get()));
    require(json_object_get_size(root) == 1, invalid);
    auto child = [](JsonObject *o, const char *key) {
        auto *node = json_object_get_member(o, key);
        require(node && JSON_NODE_HOLDS_OBJECT(node), invalid);
        return json_node_get_object(node);
    };
    bool search = json_object_has_member(root, "Search");
    bool document = json_object_has_member(root, "ReadSearchDocument");
    bool reviewed = json_object_has_member(root, "ReadReviewedContext");
    JsonObject *args = nullptr;
    for (auto name : {"ReadMission", "InspectNative", "ReadContext", "ReadReviewedContext", "Search",
                      "ReadSearchDocument"})
        if (json_object_has_member(root, name)) {
            args = child(root, name);
            break;
        }
    require(args, invalid);
    auto field = [&](const char *name, GType type, bool nullable = false) -> JsonNode * {
        auto *node = json_object_get_member(args, name);
        if (nullable && node && JSON_NODE_HOLDS_NULL(node))
            return nullptr;
        require(node && json_node_get_value_type(node) == type, invalid);
        if (type == G_TYPE_STRING)
            require(*json_node_get_string(node), invalid);
        return node;
    };
    auto text = [&](const char *name, size_t cap, bool nullable = false, bool multiline = false) {
        if (auto *node = field(name, G_TYPE_STRING, nullable)) {
            string s = json_node_get_string(node);
            require(s.size() <= cap && plain(s, multiline), invalid);
            auto *p = s.c_str();
            while (*p && g_unichar_isspace(g_utf8_get_char(p)))
                p = g_utf8_next_char(p);
            require(*p, invalid);
        }
    };
    if (search) {
        require(json_object_get_size(args) == 1, invalid);
        args = child(args, "request");
        require(json_object_get_size(args) == 5, invalid);
        text("query", 4096, false, true);
        text("conversation", 32768, true);
        auto count = json_node_get_int(field("limit", G_TYPE_INT64));
        require(count >= 1 && count <= 100, invalid);
        field("include_archived", G_TYPE_BOOLEAN);
        if (auto *n = field("before", G_TYPE_INT64, true))
            require(json_node_get_int(n) > 0 && json_node_get_int(n) < INT64_MAX, invalid);
    } else if (document) {
        require(json_object_get_size(args) == 3, invalid);
        text("conversation", 32768);
        text("event_id", 512);
        text("revision", 256);
    } else {
        require(json_object_get_size(args) == (reviewed ? 6u : 1u), invalid);
        field("id", G_TYPE_STRING);
        if (reviewed) {
            for (auto key : {"expected_revision", "expected_mission_revision"})
                field(key, G_TYPE_INT64);
            for (auto key : {"expected_cwd", "expected_mission", "expected_incarnation"})
                field(key, G_TYPE_STRING);
        }
    }
    // JSON-GLib clamps large integers to INT64_MAX. Check the actual u64
    // tokens and retain them verbatim. Fold only inter-token line breaks.
    string frame(prefix);
    frame.reserve(prefix.size() + command.size() + suffix.size());
    frame += command;
    bool quoted = false;
    for (size_t i = prefix.size(); i < frame.size(); ++i) {
        char c = frame[i];
        if (quoted && c == '\\') {
            ++i;
        } else if (c == '"') {
            quoted = !quoted;
        } else if (!quoted) {
            if (c == '\n' || c == '\r')
                frame[i] = ' ';
            else if (g_ascii_isdigit(c)) {
                uint64_t revision{};
                auto [end, ec] = from_chars(frame.data() + i, frame.data() + frame.size(), revision);
                require(ec == errc{} && revision > 0, invalid);
                i = size_t(end - frame.data()) - 1;
            } else if (search && (c == 'n' || c == 't' || c == 'f')) {
                string_view word = c == 'n' ? "null" : c == 't' ? "true" : "false";
                require(string_view(frame).substr(i).starts_with(word), invalid);
                i += word.size() - 1;
            } else
                require(string_view("{}:, \t").find(c) != string_view::npos, invalid);
        }
    }
    require(frame.find('\n') == string::npos, invalid);
    frame += suffix;
    return frame;
}

struct Fd {
    int fd;
    explicit Fd(int n) : fd(n) { require(fd >= 0); }
    ~Fd() {
        if (fd >= 0)
            close(fd);
    }
    Fd(const Fd &) = delete;
    Fd &operator=(const Fd &) = delete;
    int release() { return exchange(fd, -1); }
};

// Match ownership.rs::file_key byte-for-byte for long state directory names.
string file_key(const string &state) {
    uint64_t a = 0xcbf29ce484222325, b = 0x84222325cbf29ce4;
    for (unsigned char byte : state) {
        a = (a ^ byte) * 0x100000001b3;
        b = rotl(b ^ byte, 7) * 0x9e3779b185ebca87;
    }
    char key[33];
    g_snprintf(key, sizeof key, "%016" G_GINT64_MODIFIER "x%016" G_GINT64_MODIFIER "x", a, b);
    return key;
}

void check_owner(int fd, bool socket = false) {
    struct stat st{};
    require(fstat(fd, &st) == 0 && st.st_uid == geteuid() && !(st.st_mode & 0077) &&
            (socket ? S_ISSOCK(st.st_mode) && st.st_nlink == 1 : S_ISDIR(st.st_mode)));
}

constexpr int dir_flags = O_PATH | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW;
int directory(const string &path) {
    require(path.starts_with('/') && path.size() <= 4095 &&
            g_utf8_validate(path.data(), path.size(), nullptr));
    Fd dir(open("/", dir_flags));
    for (size_t i = 1; i < path.size();) {
        auto end = path.find('/', i);
        auto part = path.substr(i, end - i);
        require(part != "..");
        if (!part.empty() && part != ".") {
            int next = openat(dir.fd, part.c_str(), dir_flags);
            require(next >= 0);
            close(exchange(dir.fd, next));
        }
        if (end == string::npos)
            break;
        i = end + 1;
    }
    check_owner(dir.fd);
    return dir.release();
}

// Paths::existing semantics: never create directories, lease files or a host.
int endpoint() {
    auto join = [](string base, const char *path) {
        require(!base.empty());
        return base + (base.ends_with('/') ? "" : "/") + path;
    };
    string path;
    if (auto *state = g_getenv("JTERM_WORKSPACE_STATE_DIR"))
        path = state;
    else if (auto *xdg = g_getenv("XDG_STATE_HOME"))
        path = join(xdg, "jterm/agent-workspace");
    else {
        auto *home = g_getenv("HOME");
        require(home);
        path = join(home, ".local/state/jterm/agent-workspace");
    }
    Fd state(directory(path));
    const char *tmp = g_getenv("TMPDIR");
    auto run = [&] {
        if (path.size() >= 70)
            return directory(join(tmp ? tmp : "/tmp", "jterm-session-") + to_string(geteuid()) + "-" +
                             file_key(path));
        Fd dir(openat(state.fd, "run", dir_flags));
        check_owner(dir.fd);
        return dir.release();
    };
    Fd runtime(run());
    Fd leases(openat(runtime.fd, "leases", dir_flags));
    check_owner(leases.fd);
    Fd target(openat(runtime.fd, "host.sock", O_PATH | O_CLOEXEC | O_NOFOLLOW));
    check_owner(target.fd, true);
    return target.release();
}

struct Deadline {
    const atomic_bool &cancelled;
    gint64 end = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
    void check() const {
        require(!cancelled.load(), "Workspace request cancelled.");
        require(g_get_monotonic_time() < end, "Workspace host timed out.");
    }
    void wait(int fd, short events) const {
        pollfd p{fd, events, 0};
        for (;;) {
            check();
            int rc = poll(&p, 1, 40);
            if (rc > 0) {
                check();
                return;
            }
            require(rc == 0 || errno == EINTR, disconnected);
        }
    }
};

void connect_host(int fd, const Deadline &time) {
    Fd target(endpoint());
    // Linux connect() has no dirfd argument. Use the pinned socket inode
    // instead of resolving the pathname a second time after checking it.
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    g_snprintf(addr.sun_path, sizeof addr.sun_path, "/proc/self/fd/%d", target.fd);
    time.check();
    if (connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr)) {
        require(errno == EINPROGRESS);
        time.wait(fd, POLLOUT);
        int error = 0;
        socklen_t len = sizeof error;
        require(!getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &len) && error == 0);
    }
    ucred peer{};
    socklen_t len = sizeof peer;
    require(!getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &len) && len == sizeof peer && peer.pid > 0 &&
            peer.uid == geteuid());
}
} // namespace

string request(const string &command_json, const atomic_bool &cancelled) {
    Deadline time{cancelled};
    time.check();
    string frame;
    try {
        frame = encode(command_json);
    } catch (const runtime_error &) {
        throw runtime_error(invalid);
    }
    time.check();
    Fd host(socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
    connect_host(host.fd, time);
    for (size_t pos = 0; pos < frame.size();) {
        time.wait(host.fd, POLLOUT);
        auto n = send(host.fd, frame.data() + pos, frame.size() - pos, MSG_NOSIGNAL);
        if (n < 0 && (errno == EAGAIN || errno == EINTR))
            continue;
        require(n > 0, disconnected);
        pos += n;
    }
    time.end = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
    frame.clear();
    for (;;) {
        time.wait(host.fd, POLLIN);
        char bytes[16384];
        auto n = recv(host.fd, bytes, min(sizeof bytes, limit - frame.size()), 0);
        if (n < 0 && (errno == EAGAIN || errno == EINTR))
            continue;
        require(n > 0, disconnected);
        auto *end = find(bytes, bytes + n, '\n');
        frame.append(bytes, end);
        if (end != bytes + n) {
            require(!frame.empty() && g_utf8_validate(frame.data(), frame.size(), nullptr),
                    "Invalid Workspace reply.");
            time.check();
            return frame;
        }
        require(frame.size() < limit, "Workspace reply exceeds 12 MiB.");
    }
}
} // namespace temper::workspace
