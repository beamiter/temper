// Local transport from Forge's vendored terminal_remote v1 contract.
// No listener, remote network address, process launcher or terminal access.
#include "phone_link.hpp"
#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <cstring>
#include <poll.h>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <utility>

namespace temper {
namespace {
using namespace std;
constexpr size_t max_request = 16 * 1024, max_reply = 512 * 1024;
constexpr gint64 second = G_USEC_PER_SEC;

string opted_in_runtime() {
    auto *mode = g_getenv("JTERM_REMOTE");
    auto *root = g_getenv("XDG_RUNTIME_DIR");
    if ((g_strcmp0(mode, "read") && g_strcmp0(mode, "on")) || !root || *root != '/')
        return {};
    string path(root);
    while (!path.empty() && path.back() == '/')
        path.pop_back();
    return path;
}
bool is_private(const string &path, mode_t type) {
    struct stat file{};
    return lstat(path.c_str(), &file) == 0 && (file.st_mode & S_IFMT) == type && file.st_uid == geteuid() &&
           !(file.st_mode & 0077);
}
int connect_broker(const string &root) {
    auto dir = root + "/jterm-remote-v1", path = dir + "/temper.sock";
    sockaddr_un endpoint{};
    if (path.size() >= sizeof endpoint.sun_path || !is_private(root, S_IFDIR) || !is_private(dir, S_IFDIR) ||
        !is_private(path, S_IFSOCK))
        return -1;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;
    endpoint.sun_family = AF_UNIX;
    memcpy(endpoint.sun_path, path.data(), path.size());
    ucred peer{};
    socklen_t size = sizeof peer;
    if (connect(fd, reinterpret_cast<sockaddr *>(&endpoint), sizeof endpoint) ||
        getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) || size != sizeof peer ||
        peer.uid != geteuid()) {
        close(fd);
        return -1;
    }
    return fd;
}

// v1 uses a request object containing scalars and at most one input object.
// Check depth before parsing. JSON-GLib strings cannot represent embedded NUL.
// Distinguish an escaped backslash followed by "u0000" from an actual escape.
bool wire_shape(string_view text) {
    if (!g_utf8_validate(text.data(), text.size(), nullptr))
        return false;
    int depth = 0;
    bool quoted = false, done = false;
    for (size_t i = 0; i < text.size(); ++i) {
        auto c = text[i];
        if (quoted) {
            if (static_cast<unsigned char>(c) < 0x20)
                return false;
            if (c == '"')
                quoted = false;
            else if (c == '\\') {
                if (++i == text.size() || !strchr("\"\\/bfnrtu", text[i]))
                    return false;
                if (text[i] == 'u') {
                    auto hex = text.substr(i + 1, 4);
                    if (hex.size() != 4 || hex == "0000")
                        return false;
                    for (char digit : hex)
                        if (!g_ascii_isxdigit(digit))
                            return false;
                    i += 4;
                }
            }
            continue;
        }
        if (c == ' ' || c == '\n' || c == '\r' || c == '\t')
            continue;
        if (done || (!depth && c != '{'))
            return false;
        if (c == '"')
            quoted = true;
        else if (c == '{') {
            if (++depth > 2)
                return false;
        } else if (c == '}')
            done = --depth == 0;
        else if (g_ascii_isdigit(c)) {
            // The only numeric request field is a decimal u32 generation.
            uint32_t value;
            auto *first = text.data() + i;
            auto [end, error] = from_chars(first, text.data() + text.size(), value);
            if (error != errc{} || (c == '0' && end != first + 1))
                return false;
            i += end - first - 1;
        } else if (text.substr(i).starts_with("false"))
            i += 4;
        else if (text.substr(i).starts_with("true") || text.substr(i).starts_with("null"))
            i += 3;
        else if (c != ',' && c != ':')
            return false;
    }
    return done;
}

JsonObject *parse_request(string_view data) {
    if (!wire_shape(data))
        return nullptr;
    g_autoptr(JsonParser) parser = json_parser_new();
#if JSON_CHECK_VERSION(1, 10, 0)
    json_parser_set_strict(parser, true);
#endif
    // A repeated name overwrites the previous member in JSON-GLib. Compare
    // parser events with retained fields for both outer and inner objects.
    struct Counts {
        unsigned seen = 0, kept = 0;
    } fields;
    g_signal_connect(parser, "object-member",
                     G_CALLBACK(+[](JsonParser *, JsonObject *, const char *, Counts *n) { ++n->seen; }),
                     &fields);
    g_signal_connect(parser, "object-end", G_CALLBACK(+[](JsonParser *, JsonObject *o, Counts *n) {
                         n->kept += json_object_get_size(o);
                     }),
                     &fields);
    if (!json_parser_load_from_data(parser, data.data(), data.size(), nullptr) || fields.seen != fields.kept)
        return nullptr;
    auto *root = json_parser_get_root(parser);
    return root && JSON_NODE_HOLDS_OBJECT(root) ? json_node_dup_object(root) : nullptr;
}
} // namespace

struct PhoneLink::State {
    const string runtime = opted_in_runtime();
    const bool writable = !g_strcmp0(g_getenv("JTERM_REMOTE"), "on");
    Dispatch dispatch;
    int fd = -1;
    uint64_t epoch = 0;
    gint64 deadline = 0;
    array<char, max_request> input{};
    size_t used = 0, length = 0, sent = 0;
    string response;
    bool handling = false;

    explicit State(Dispatch fn) : dispatch(std::move(fn)) {}
    ~State() {
        if (fd >= 0)
            close(fd);
    }
    void disconnect() {
        close(exchange(fd, -1));
        used = length = sent = 0;
        response.clear();
        deadline = g_get_monotonic_time() + 2 * second;
    }
    void flush() {
        auto n = send(fd, response.data() + sent, response.size() - sent, MSG_NOSIGNAL);
        if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
            return;
        if (n <= 0)
            return disconnect();
        sent += n;
        if (sent == response.size()) {
            sent = 0;
            response.clear();
            deadline = g_get_monotonic_time() + 10 * second;
        }
    }
    void answer() {
        g_autoptr(JsonObject) request = parse_request({input.data(), length});
        used = length = 0;
        if (!request || g_get_monotonic_time() >= deadline)
            return disconnect();
        g_autoptr(JsonNode) reply = json_node_new(JSON_NODE_OBJECT);
        auto *op = json_object_get_member(request, "op");
        if (!writable && op && json_node_get_value_type(op) == G_TYPE_STRING &&
            !g_strcmp0(json_node_get_string(op), "write")) {
            auto *readonly = json_object_new();
            json_object_set_string_member(readonly, "status", "read_only");
            json_node_take_object(reply, readonly);
        } else {
            handling = true;
            JsonObject *result = nullptr;
            try {
                result = dispatch(request);
            } catch (...) {
                // Dispatch may already have accepted the operation. Never replay it.
                handling = false;
                return disconnect();
            }
            handling = false;
            if (!result)
                return disconnect();
            json_node_take_object(reply, result);
        }
        g_autofree auto *data = json_to_string(reply, false);
        auto size = data ? strlen(data) : 0;
        if (!size || size > max_reply)
            return disconnect();
        auto prefix = GUINT32_TO_BE(guint32(size));
        response.assign(reinterpret_cast<const char *>(&prefix), 4);
        response.append(data, size);
        deadline = g_get_monotonic_time() + 2 * second;
        flush();
    }
    void tick() {
        if (runtime.empty() || handling || !dispatch)
            return;
        auto now = g_get_monotonic_time();
        if (fd < 0) {
            if (now < deadline)
                return;
            fd = connect_broker(runtime);
            if (fd < 0) {
                deadline = now + 2 * second;
                return;
            }
            static atomic<uint64_t> next{};
            epoch = ++next;
            deadline = now + 10 * second;
        }
        // Drop incomplete and queued work from a disconnected broker.
        pollfd peer{fd, POLLRDHUP, 0};
        if (now >= deadline || (poll(&peer, 1, 0) > 0 && peer.revents))
            return disconnect();
        if (!response.empty())
            return flush();
        // Read exactly one length and one body. Backpressure leaves further
        // requests in the socket until the previous reply is fully sent.
        for (int i = 0; i < 2; ++i) {
            size_t need = length ? length : 4;
            auto n = recv(fd, input.data() + used, need - used, 0);
            if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
                return;
            if (n <= 0)
                return disconnect();
            if (!length && !used)
                deadline = now + 900 * 1000;
            used += n;
            if (used < need)
                return;
            if (length)
                return answer();
            guint32 prefix;
            memcpy(&prefix, input.data(), 4);
            length = GUINT32_FROM_BE(prefix);
            used = 0;
            if (!length || length > max_request)
                return disconnect();
        }
    }
};

PhoneLink::PhoneLink(Dispatch dispatch) : state(make_unique<State>(std::move(dispatch))) {
}
PhoneLink::~PhoneLink() = default;
void PhoneLink::tick() {
    state->tick();
}
uint64_t PhoneLink::connection() const {
    return state->fd < 0 ? 0 : state->epoch;
}
bool PhoneLink::ended() const {
    return state->fd < 0 && state->epoch != 0;
}
} // namespace temper
