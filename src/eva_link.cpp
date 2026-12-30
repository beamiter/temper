// Legacy host protocol as specified by Forge/Anvil's vendored companion
// client and companion-protocol. This link never sees shell or pane data.
#include "eva_link.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <json-glib/json-glib.h>
#include <optional>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <utility>

namespace temper {
namespace {
using namespace std;
constexpr size_t max_frame = 65536;
constexpr size_t max_pending = 4 * max_frame;
constexpr char surface[] = "eva-overlay";

string environment(const char *name) {
    auto *s = g_getenv(name);
    return s ? s : "";
}
string socket_path() {
    if (g_getenv("EVA_COMPANION_SOCKET"))
        return environment("EVA_COMPANION_SOCKET");
    auto base = environment("XDG_RUNTIME_DIR");
    return base.empty() ? "" : base + "/jcompanion/eva.sock";
}
bool identifier(const string &name) {
    return !name.empty() && name.size() <= 128 && ranges::all_of(name, [](unsigned char c) {
        return g_ascii_isalnum(c) || c == '-' || c == '_' || c == '.' || c == ':';
    });
}
bool valid_mode(const string &s) {
    return s == "follow_me" || s == "stay_here" || s == "hidden";
}
bool profile(const string &skin, const string &motion) {
    constexpr string_view names[] = {"cat", "fox", "robot", "ghost", "cursor", "beetle", "night", "stardust"};
    return ranges::find(names, skin) != end(names) &&
           (motion == "static" || motion == "calm" || motion == "full");
}
bool local_endpoint(const string &path) {
    if (path.empty() || path.front() != '/' || path.size() >= sizeof(sockaddr_un::sun_path) ||
        path.find('\0') != string::npos)
        return false;
    struct stat dir{}, file{};
    auto parent = path.substr(0, path.rfind('/'));
    return lstat(parent.c_str(), &dir) == 0 && S_ISDIR(dir.st_mode) && dir.st_uid == geteuid() &&
           !(dir.st_mode & 0077) && lstat(path.c_str(), &file) == 0 && S_ISSOCK(file.st_mode) &&
           file.st_uid == geteuid() && !(file.st_mode & 0077);
}
int connect_local(const string &path) {
    if (!local_endpoint(path))
        return -1;
    auto fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0)
        return -1;
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    memcpy(address.sun_path, path.data(), path.size());
    ucred peer{};
    socklen_t size = sizeof(peer);
    // Linux AF_UNIX reports EAGAIN for a full accept queue. Retry later
    // rather than blocking the GTK frame clock or using another endpoint.
    if (connect(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) != 0 ||
        getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) != 0 || size != sizeof(peer) ||
        peer.uid != geteuid()) {
        close(fd);
        return -1;
    }
    return fd;
}

JsonObject *request(const char *type) {
    auto *obj = json_object_new();
    json_object_set_string_member(obj, "type", type);
    return obj;
}
void set(JsonObject *o, const char *name, const string &value) {
    json_object_set_string_member(o, name, value.c_str());
}
string field(JsonObject *o, const char *name) {
    auto *n = json_object_get_member(o, name);
    return n && json_node_get_value_type(n) == G_TYPE_STRING ? json_node_get_string(n) : "";
}
optional<uint64_t> integer(JsonObject *o, const char *name) {
    auto *n = json_object_get_member(o, name);
    if (!n || json_node_get_value_type(n) != G_TYPE_INT64 || json_node_get_int(n) < 0)
        return {};
    return uint64_t(json_node_get_int(n));
}
optional<bool> flag(JsonObject *o, const char *name) {
    auto *n = json_object_get_member(o, name);
    if (!n || json_node_get_value_type(n) != G_TYPE_BOOLEAN)
        return {};
    return json_node_get_boolean(n) != 0;
}

bool valid(EvaRect r) {
    return r.width > 0 && r.height > 0 && abs(r.x) < 1e7 && abs(r.y) < 1e7 && r.width < 1e7 && r.height < 1e7;
}
JsonObject *rectangle(EvaRect rect) {
    auto *obj = json_object_new();
    json_object_set_double_member(obj, "x", rect.x);
    json_object_set_double_member(obj, "y", rect.y);
    json_object_set_double_member(obj, "width", rect.width);
    json_object_set_double_member(obj, "height", rect.height);
    return obj;
}
JsonArray *regions(const vector<EvaRect> &rects) {
    auto *a = json_array_new();
    for (auto r : rects)
        json_array_add_object_element(a, rectangle(r));
    return a;
}
struct Geometry {
    EvaRect viewport;
    vector<EvaRect> candidates, exclusions;
    bool operator==(const Geometry &) const = default;
};

struct Token {
    string companion, host, boot, surface_id;
    uint64_t incarnation, epoch;
    bool operator==(const Token &) const = default;

    JsonObject *encode() const {
        auto *obj = json_object_new();
        set(obj, "companion_id", companion);
        set(obj, "host_id", host);
        set(obj, "boot_id", boot);
        set(obj, "surface_id", surface_id);
        json_object_set_int_member(obj, "incarnation", incarnation);
        json_object_set_int_member(obj, "epoch", epoch);
        return obj;
    }
};
optional<Token> read_token(JsonObject *obj) {
    auto *node = json_object_get_member(obj, "token");
    if (!node || !JSON_NODE_HOLDS_OBJECT(node))
        return {};
    auto *t = json_node_get_object(node);
    if (json_object_get_size(t) != 6)
        return {};
    Token token{field(t, "companion_id"),
                field(t, "host_id"),
                field(t, "boot_id"),
                field(t, "surface_id"),
                integer(t, "incarnation").value_or(0),
                integer(t, "epoch").value_or(0)};
    if (!identifier(token.companion) || !identifier(token.host) || !identifier(token.boot) ||
        !identifier(token.surface_id) || !token.incarnation || !token.epoch)
        return {};
    return token;
}
} // namespace

struct EvaLink::State {
    string path, session, host, boot, companion;
    int fd = -1;
    string received, outgoing;
    gint64 retry_at = 0, deadline = 0;
    uint64_t sequence = 0, generation = 0, revision = 0, epoch = 0, geometry_rev = 0, serial = 0;
    bool accepted = false, closing = false, withdrawn = false, closed = false;
    // A lost socket is not proof that the old window has cleared. Retain
    // the exact old token across reconnects, including a new daemon boot.
    optional<Token> current, retirement;
    bool announced = false, submitted = false;
    string notice = "Waiting for Shared Eva";
    string pose = "idle", skin = "cat", motion = "static", mode = "follow_me";
    bool recovery = false, calm = false;

    optional<Geometry> geometry;
    optional<bool> focus;
    optional<pair<bool, bool>> input;
    bool geometry_dirty = false, focus_dirty = false, input_dirty = false;

    State(string path, string session) : path(std::move(path)), session(std::move(session)) {
        g_autofree auto *uuid = g_uuid_string_random();
        host = "temper-" + string(uuid);
    }
    ~State() {
        if (fd >= 0)
            close(fd);
    }
    string key(const Token &token) const {
        return host + "/" + to_string(generation) + "/" + token.boot + "/" + to_string(token.epoch);
    }
    void revoke() {
        if (!current)
            return;
        retirement = exchange(current, nullopt);
        submitted = false;
        announced = false;
        pose = "idle";
    }
    void disconnect(const char *reason) {
        if (fd >= 0)
            close(exchange(fd, -1));
        revoke();
        submitted = false;
        accepted = false;
        recovery = calm = false;
        received.clear();
        outgoing.clear();
        notice = reason;
        retry_at = g_get_monotonic_time() + G_USEC_PER_SEC;
        if (closing && !retirement)
            closed = true;
    }
    void queue(JsonObject *body) {
        g_autoptr(JsonNode) root = json_node_new(JSON_NODE_OBJECT);
        auto *obj = json_object_new();
        json_node_take_object(root, obj);
        json_object_set_object_member(obj, "body", body);
        if (fd < 0)
            return;
        json_object_set_int_member(obj, "protocol_version", 1);
        json_object_set_int_member(obj, "source_seq", ++sequence);
        set(obj, "source_id", host);
        set(obj, "event_id", host + "-1-" + to_string(sequence));
        set(obj, "boot_id", accepted ? boot : "");
        set(obj, "session_id", session);
        g_autofree char *json = json_to_string(root, false);
        auto n = strlen(json);
        if (n > max_frame || n + 4 + outgoing.size() > max_pending) {
            disconnect("Shared Eva queue full");
            return;
        }
        auto prefix = GUINT32_TO_BE(guint32(n));
        outgoing.append(reinterpret_cast<const char *>(&prefix), 4);
        outgoing.append(json, n);
    }
    void start() {
        if (closed || g_get_monotonic_time() < retry_at)
            return;
        if (!identifier(session) || path.empty()) {
            notice = "Shared Eva requires a local graphical session";
            return;
        }
        fd = connect_local(path);
        if (fd < 0) {
            disconnect("Shared Eva coordinator unavailable");
            return;
        }
        ++generation;
        sequence = 0;
        deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
        auto *hello = request("hello");
        auto *identity = json_object_new();
        set(identity, "id", host);
        json_object_set_int_member(identity, "incarnation", 1);
        set(identity, "surface_id", surface);
        set(identity, "retirement", "native_presented");
        json_object_set_object_member(hello, "host", identity);
        queue(hello);
        notice = "Connecting to Shared Eva";
    }
    void publish() {
        if (!accepted || closing)
            return;
        if (geometry_dirty && geometry) {
            auto *obj = request("geometry");
            json_object_set_int_member(obj, "revision", ++geometry_rev);
            json_object_set_object_member(obj, "viewport", rectangle(geometry->viewport));
            json_object_set_array_member(obj, "candidates", regions(geometry->candidates));
            json_object_set_array_member(obj, "exclusions", regions(geometry->exclusions));
            queue(obj);
            geometry_dirty = false;
        }
        if (focus_dirty && focus) {
            auto *obj = request("focus");
            json_object_set_boolean_member(obj, "focused", *focus);
            queue(obj);
            focus_dirty = false;
        }
        if (input_dirty && input) {
            auto *obj = request("input");
            json_object_set_boolean_member(obj, "active", input->first);
            json_object_set_boolean_member(obj, "selecting", input->second);
            queue(obj);
            input_dirty = false;
        }
    }

    bool reply(JsonObject *obj) {
        auto type = field(obj, "type");
        if (type == "rejected") {
            disconnect("Shared Eva declined this host");
            return true;
        }
        if (!accepted) {
            if (type != "accepted" || json_object_get_size(obj) != 4 || field(obj, "session_id") != session)
                return false;
            auto next_boot = field(obj, "boot_id"), next_companion = field(obj, "companion_id");
            if (!identifier(next_boot) || !identifier(next_companion))
                return false;
            if (boot != next_boot) {
                revision = epoch = 0;
            } else if (companion != next_companion)
                return false;
            boot = std::move(next_boot);
            companion = std::move(next_companion);
            pose = "idle";
            skin = "cat";
            motion = "static";
            mode = "follow_me";
            accepted = true;
            withdrawn = false;
            notice = "Shared Eva connected";
            if (closing)
                queue(request("withdraw"));
            else {
                geometry_dirty = focus_dirty = input_dirty = true;
                publish();
            }
            return true;
        }
        if (type == "prepare") {
            auto proposed = integer(obj, "epoch");
            if (!proposed || !*proposed)
                return false;
            if (!retirement && !closing && *proposed > epoch) {
                auto *r = request("prepared");
                json_object_set_int_member(r, "epoch", *proposed);
                queue(r);
            }
        } else if (type == "grant") {
            auto token = read_token(obj);
            auto rev = integer(obj, "revision");
            if (!token || !rev || json_object_get_size(obj) != 3)
                return false;
            if (token->host != host || token->incarnation != 1 || token->surface_id != surface ||
                token->companion != companion || token->boot != boot || *rev < revision ||
                token->epoch <= epoch || retirement)
                return true;
            // Never replace an outstanding surface obligation with a second
            // grant. An out-of-order coordinator must first retire the old one.
            if (current)
                return false;
            current = token;
            epoch = token->epoch;
            revision = *rev;
            announced = withdrawn = false;
            if (closing)
                queue(request("withdraw"));
        } else if (type == "revoke" || type == "retirement_accepted") {
            auto token = read_token(obj);
            if (!token || json_object_get_size(obj) != 2)
                return false;
            if (type == "revoke") {
                if (token == current)
                    revoke();
            } else if (submitted && token == retirement) {
                retirement.reset();
                submitted = false;
            }
        } else if (type == "snapshot") {
            auto rev = integer(obj, "revision");
            auto blocked = flag(obj, "recovery_blocked");
            auto next_mode = field(obj, "mode"), next_pose = field(obj, "pose");
            auto *node = json_object_get_member(obj, "token");
            auto token = read_token(obj);
            if (!rev || !blocked || !valid_mode(next_mode) || !identifier(next_pose) || !node ||
                (!JSON_NODE_HOLDS_NULL(node) && !token))
                return false;
            if (*rev >= revision) {
                revision = *rev;
                recovery = *blocked;
                mode = std::move(next_mode);
                // Snapshots can invalidate a grant but can never create one.
                if (current && token != current)
                    revoke();
                pose = current ? next_pose : "idle";
            }
        } else if (type == "withdrawal_accepted") {
            if (closing && field(obj, "host_id") == host && integer(obj, "incarnation") == 1)
                withdrawn = true;
        } else if (type == "appearance") {
            auto next_skin = field(obj, "skin"), next_motion = field(obj, "motion");
            if (!profile(next_skin, next_motion))
                return false;
            skin = std::move(next_skin);
            motion = std::move(next_motion);
        } else if (type == "comfort") {
            auto quiet = flag(obj, "quiet"), night = flag(obj, "night");
            if (!quiet || !night)
                return false;
            calm = *quiet || *night;
        } else if (type == "operation_error") {
            notice = "Shared Eva could not complete the request";
        } else if (!identifier(type) || type == "accepted" || type == "host_accepted")
            return false;
        return true;
    }

    bool decode(string_view bytes) {
        if (bytes.find('\0') != string_view::npos || bytes.find("\\u0000") != string_view::npos)
            return false;
        g_autoptr(JsonParser) parser = json_parser_new();
#if JSON_CHECK_VERSION(1, 10, 0)
        json_parser_set_strict(parser, true);
#endif
        // JSON-GLib otherwise replaces duplicate names silently. Compare the
        // parsed field count to the retained count, including nested tokens.
        struct Count {
            unsigned seen = 0, stored = 0;
        } count;
        g_signal_connect(parser, "object-member",
                         G_CALLBACK(+[](JsonParser *, JsonObject *, const char *, Count *c) { ++c->seen; }),
                         &count);
        g_signal_connect(parser, "object-end", G_CALLBACK(+[](JsonParser *, JsonObject *o, Count *c) {
                             c->stored += json_object_get_size(o);
                         }),
                         &count);
        if (!json_parser_load_from_data(parser, bytes.data(), bytes.size(), nullptr) ||
            count.seen != count.stored)
            return false;
        auto *root = json_parser_get_root(parser);
        return root && JSON_NODE_HOLDS_OBJECT(root) && reply(json_node_get_object(root));
    }
    void read_frames() {
        array<char, 8192> chunk;
        unsigned count = 0;
        for (int i = 0; i < 16 && fd >= 0; ++i) {
            auto n = recv(fd, chunk.data(), chunk.size(), 0);
            if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
                return;
            if (n <= 0)
                return disconnect("Shared Eva disconnected");
            received.append(chunk.data(), n);
            size_t pos = 0;
            while (received.size() - pos >= 4) {
                guint32 header;
                memcpy(&header, received.data() + pos, 4);
                auto size = GUINT32_FROM_BE(header);
                if (!size || size > max_frame)
                    return disconnect("Shared Eva invalid frame size");
                if (received.size() - pos - 4 < size)
                    break;
                if (++count > 200 || !decode(string_view(received).substr(pos + 4, size)))
                    return disconnect("Shared Eva invalid reply");
                if (fd < 0)
                    return;
                pos += 4 + size;
            }
            received.erase(0, pos);
        }
    }
    void flush() {
        if (fd < 0 || outgoing.empty())
            return;
        auto n = send(fd, outgoing.data(), outgoing.size(), MSG_NOSIGNAL);
        if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
            return;
        if (n <= 0)
            return disconnect("Shared Eva disconnected");
        outgoing.erase(0, n);
    }
};

EvaLink::EvaLink() : EvaLink(socket_path(), environment("XDG_SESSION_ID")) {
}
EvaLink::EvaLink(string path, string session)
    : state(make_unique<State>(std::move(path), std::move(session))) {
}
EvaLink::~EvaLink() = default;
void EvaLink::tick() {
    auto &s = *state;
    if (s.fd < 0)
        s.start();
    if (s.fd < 0)
        return;
    if (!s.accepted && g_get_monotonic_time() > s.deadline)
        return s.disconnect("Shared Eva handshake timed out");
    s.publish();
    s.flush();
    s.read_frames();
    s.flush();
}
bool EvaLink::ready() const {
    return state->accepted;
}
bool EvaLink::authorized() const {
    return ready() && state->current && !state->closing && !blocked();
}
bool EvaLink::blocked() const {
    return state->recovery || state->mode == "hidden";
}
bool EvaLink::retiring() const {
    return state->retirement.has_value();
}
string EvaLink::key() const {
    return authorized() ? state->key(*state->current) : "";
}
string EvaLink::pending_key() const {
    return ready() && retiring() && !state->submitted ? state->key(*state->retirement) : "";
}
string EvaLink::status() const {
    if (!ready())
        return state->notice;
    if (retiring())
        return state->submitted ? "Waiting for Eva retirement acknowledgement" : "Clearing Eva";
    if (state->closing)
        return "Withdrawing Eva";
    if (state->recovery)
        return "Waiting for the previous Eva window to clear";
    if (state->mode == "hidden")
        return "Shared Eva hidden";
    if (authorized())
        return "Shared Eva in this window";
    return state->notice;
}
string EvaLink::skin() const {
    return state->skin;
}
string EvaLink::motion() const {
    return state->calm && state->motion == "full" ? "calm" : state->motion;
}
string EvaLink::mode() const {
    return state->mode;
}
string EvaLink::pose() const {
    return state->pose;
}
void EvaLink::presented(const string &k) {
    if (k.empty() || k != key() || state->announced)
        return;
    auto *body = request("presented");
    json_object_set_object_member(body, "token", state->current->encode());
    state->announced = true;
    state->queue(body);
}
void EvaLink::retired(const string &k, uint64_t serial) {
    if (k.empty() || k != pending_key() || serial <= state->serial || serial > G_MAXINT64)
        return;
    auto *body = request("retired");
    json_object_set_object_member(body, "token", state->retirement->encode());
    json_object_set_int_member(body, "presentation_serial", serial);
    state->serial = serial;
    state->submitted = true;
    state->queue(body);
}
void EvaLink::geometry(EvaRect viewport, vector<EvaRect> candidates, vector<EvaRect> exclusions) {
    if (!valid(viewport) || candidates.size() > 64 || exclusions.size() > 64 ||
        !ranges::all_of(candidates, valid) || !ranges::all_of(exclusions, valid)) {
        candidates.clear();
        exclusions.clear();
        if (!valid(viewport))
            viewport = {0, 0, 1, 1};
    }
    Geometry g{viewport, std::move(candidates), std::move(exclusions)};
    if (state->geometry != g) {
        state->geometry = std::move(g);
        state->geometry_dirty = true;
    }
}
void EvaLink::focus(bool focused) {
    if (state->focus != focused) {
        state->focus = focused;
        state->focus_dirty = true;
    }
}
void EvaLink::input(bool active, bool selecting) {
    pair next{active, selecting};
    if (state->input != next) {
        state->input = next;
        state->input_dirty = true;
    }
}
void EvaLink::presence(const string &mode) {
    if (!ready() || state->closing || !valid_mode(mode))
        return;
    auto *body = request("presence");
    set(body, "mode", mode);
    state->queue(body);
}
void EvaLink::recall() {
    if (!ready() || state->closing)
        return;
    state->publish();
    state->queue(request("recall"));
}
void EvaLink::appearance(const string &skin, const string &motion) {
    if (!ready() || state->closing || !profile(skin, motion))
        return;
    auto *body = request("appearance");
    set(body, "skin", skin);
    set(body, "motion", motion);
    state->queue(body);
}
void EvaLink::withdraw() {
    if (state->closing)
        return;
    state->closing = true;
    if (ready()) {
        state->queue(request("withdraw"));
        state->flush();
    } else if (!retiring())
        state->disconnect("Shared Eva closed");
}
bool EvaLink::cleared_to_close() const {
    return state->closing && !state->current && !retiring() && (state->withdrawn || state->closed);
}
} // namespace temper
