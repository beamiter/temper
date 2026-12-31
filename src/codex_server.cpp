#include "agent_cli.hpp"
#include "codex.hpp"
#include "codex_json.hpp"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <filesystem>
#include <json-glib/json-glib.h>
#include <poll.h>
#include <sstream>
#include <stdexcept>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

namespace temper::codex {
namespace {
using namespace std;
namespace fs = filesystem;
constexpr size_t max_wire = 16 * 1024 * 1024;

bool valid(const string &s) {
    if (s.size() > 4096 || !g_utf8_validate(s.data(), s.size(), nullptr))
        return false;
    for (auto *p = s.c_str(); *p; p = g_utf8_next_char(p)) {
        auto c = g_utf8_get_char(p);
        if (g_unichar_iscntrl(c) || g_unichar_type(c) == G_UNICODE_FORMAT || c == 0x2028 || c == 0x2029)
            return false;
    }
    return true;
}

// Neither the launcher nor its interpreter may be resolved relative to a
// project. Keep launcher symlink names (notably npm shims) when executing.
vector<string> environment(const string &program, const string &project) {
    error_code ec;
    auto root = fs::canonical(project, ec).string();
    if (ec || root == "/" || !fs::is_directory(root, ec))
        throw runtime_error("Select an available local project directory.");
    auto outside = [&](const string &name) {
        return name != root && !name.starts_with(root + "/") && name != project &&
               !name.starts_with(project + "/");
    };
    auto trusted = [&](const fs::path &path) {
        // Also reject a project-owned symlink to an otherwise trusted tool.
        auto resolved = fs::canonical(path, ec).string();
        return !ec && outside(path.lexically_normal().string()) && outside(resolved);
    };
    if (program.empty() || !trusted(program) || !trusted(fs::path(program).parent_path()))
        throw runtime_error("Install Codex CLI on an absolute PATH outside this project.");
    string path;
    istringstream entries(g_getenv("PATH"));
    for (string dir; getline(entries, dir, ':');) {
        if (!dir.starts_with('/') || !valid(dir) || !trusted(dir))
            continue;
        if (!path.empty())
            path += ':';
        path += dir;
    }
    if (path.empty())
        throw runtime_error("No absolute directories available on the Codex CLI PATH.");
    vector<string> env{"PATH=" + path, "PWD=/", "LC_ALL=C.UTF-8"};
    for (auto *key : {"HOME", "CODEX_HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME",
                      "XDG_CACHE_HOME", "XDG_RUNTIME_DIR", "TMPDIR"}) {
        if (auto *dir = g_getenv(key); dir && *dir) {
            if (!g_path_is_absolute(dir)) {
                if (string_view(key) == "CODEX_HOME" || string_view(key) == "HOME")
                    throw runtime_error("Codex requires absolute local configuration paths.");
                continue;
            }
            env.emplace_back(string(key) + "=" + dir);
        }
    }
    return env;
}

// A notification has no id. Never answer a server-initiated request, even
// when its id happens to coincide with a request we made.
string decode(string_view line, int expected, bool single_thread) {
    auto parser = parse_codex_object(line);
    auto *root = json_parser_get_root(parser.get());
    auto *obj = json_node_get_object(root);
    auto *id = json_object_get_member(obj, "id");
    auto *result = json_object_get_member(obj, "result");
    auto *method = json_object_get_member(obj, "method");
    if (json_object_has_member(obj, "error"))
        throw runtime_error("Codex rejected the local history request.");
    if (!id && !result && method && json_node_get_value_type(method) == G_TYPE_STRING &&
        *json_node_get_string(method))
        return {};
    if (method || !id || json_node_get_value_type(id) != G_TYPE_INT64 || json_node_get_int(id) != expected ||
        !result || !JSON_NODE_HOLDS_OBJECT(result))
        throw runtime_error("Unexpected response from the local Codex app-server.");
    if (single_thread) {
        // Check the raw count before parse_list drops duplicates and unrelated projects.
        auto *rows = json_object_get_member(json_node_get_object(result), "data");
        if (!rows || !JSON_NODE_HOLDS_ARRAY(rows) || json_array_get_length(json_node_get_array(rows)) != 1)
            throw runtime_error("Could not confirm this conversation in the current account and project.");
    }
    g_autofree char *json = json_to_string(result, false);
    return json;
}

struct Server {
    const atomic_bool &cancel;
    const gint64 deadline = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
    int fd = -1;
    GPid child = 0;
    string pending;
    size_t received = 0;

    void check() const {
        if (cancel.load())
            throw runtime_error("Codex request cancelled.");
        if (g_get_monotonic_time() >= deadline)
            throw runtime_error("Codex app-server timed out.");
    }

    explicit Server(const atomic_bool &stop, const string &project) : cancel(stop) {
        check();
        auto program = find_cli_program("codex");
        auto vars = environment(program, project);
        vector<const char *> env;
        for (auto &var : vars)
            env.push_back(var.c_str());
        env.push_back(nullptr);
        const char *argv[] = {program.c_str(), "app-server", "--listen", "stdio://", nullptr};
        check();
        // A full-duplex local socket allows MSG_NOSIGNAL without changing
        // SIGPIPE handling for other GTK workers or children.
        int pair[2];
        if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair))
            throw runtime_error("Cannot open the Codex process stream.");
        auto flags = GSpawnFlags(G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_STDERR_TO_DEV_NULL);
        bool ok = g_spawn_async_with_pipes_and_fds(
            "/", argv, env.data(), flags,
            [](gpointer) {
                if (setpgid(0, 0))
                    _exit(126);
            },
            nullptr, pair[1], pair[1], -1, nullptr, nullptr, 0, &child, nullptr, nullptr, nullptr, nullptr);
        close(pair[1]);
        if (!ok) {
            close(pair[0]);
            throw runtime_error("Cannot launch the local Codex app-server.");
        }
        fd = pair[0];
    }

    Server(const Server &) = delete;
    Server &operator=(const Server &) = delete;

    ~Server() {
        // Allow a short normal EOF shutdown. Keep the leader unreaped until
        // the group is stopped, so its process group id cannot be recycled.
        shutdown(fd, SHUT_WR);
        close(fd);
        for (int i = 0; i < 20; ++i) {
            siginfo_t info{};
            auto rc = waitid(P_PID, child, &info, WEXITED | WNOHANG | WNOWAIT);
            if (rc < 0 && errno == ECHILD) {
                g_spawn_close_pid(child);
                return;
            }
            if (!rc && info.si_pid)
                break;
            if (i == 10)
                kill(-child, SIGTERM);
            g_usleep(10000);
        }
        kill(-child, SIGKILL);
        while (waitpid(child, nullptr, 0) < 0 && errno == EINTR) {
        }
        g_spawn_close_pid(child);
    }

    void ready(short events) const {
        for (;;) {
            check();
            pollfd p{fd, events, 0};
            auto n = poll(&p, 1, 50);
            if (n > 0)
                return;
            if (n < 0 && errno != EINTR)
                throw runtime_error("Cannot wait for Codex.");
        }
    }

    void write_line(string text) const {
        text += '\n';
        size_t pos = 0;
        while (pos < text.size()) {
            ready(POLLOUT);
            auto n = send(fd, text.data() + pos, text.size() - pos, MSG_DONTWAIT | MSG_NOSIGNAL);
            if (n < 0 && (errno == EINTR || errno == EAGAIN))
                continue;
            if (n <= 0)
                throw runtime_error("Codex disconnected before the request was sent.");
            pos += n;
        }
    }

    string response(int id, bool single_thread = false) {
        size_t scan = 0;
        for (;;) {
            check();
            auto end = pending.find('\n', scan);
            if (end != string::npos) {
                auto result = decode(string_view(pending).substr(0, end), id, single_thread);
                pending.erase(0, end + 1);
                scan = 0;
                if (!result.empty()) {
                    check();
                    return result;
                }
                continue;
            }
            scan = pending.size();
            ready(POLLIN);
            char bytes[16384];
            auto n = recv(fd, bytes, sizeof bytes, MSG_DONTWAIT);
            if (n < 0 && (errno == EINTR || errno == EAGAIN))
                continue;
            if (n <= 0)
                throw runtime_error("Codex disconnected before returning a complete response.");
            received += n;
            if (received > max_wire)
                throw runtime_error("Codex response exceeds 16 MiB.");
            pending.append(bytes, n);
        }
    }
};

string query(const string &project, const string &thread, const string &cursor, bool read = false) {
    g_autoptr(JsonNode) node = json_node_new(JSON_NODE_OBJECT);
    auto *obj = json_object_new();
    json_node_take_object(node, obj);
    json_object_set_int_member(obj, "id", read ? 3 : 2);
    json_object_set_string_member(obj, "method", read ? "thread/read" : "thread/list");
    auto *params = json_object_new();
    json_object_set_object_member(obj, "params", params);
    if (!read) {
        json_object_set_string_member(params, "cwd", project.c_str());
        json_object_set_int_member(params, "limit", 40);
        json_object_set_boolean_member(params, "archived", false);
        json_object_set_boolean_member(params, "currentAccountOnly", true);
        json_object_set_boolean_member(params, "useStateDbOnly", true);
        json_object_set_string_member(params, "sortKey", "updated_at");
        if (!thread.empty()) {
            auto *ids = json_array_new();
            json_array_add_string_element(ids, thread.c_str());
            json_object_set_array_member(params, "includedThreadIds", ids);
        }
        if (!cursor.empty())
            json_object_set_string_member(params, "cursor", cursor.c_str());
        else
            json_object_set_null_member(params, "cursor");
    } else {
        json_object_set_string_member(params, "threadId", thread.c_str());
        json_object_set_boolean_member(params, "includeTurns", true);
    }
    g_autofree char *json = json_to_string(node, false);
    return json;
}
} // namespace

string request(const string &project, const string &thread_id, const string &cursor,
               const atomic_bool &cancelled) {
    if (!project.starts_with('/') || !valid(project) || project.ends_with('/') ||
        fs::path(project).lexically_normal().string() != project || !valid(cursor) ||
        (!thread_id.empty() && !cursor.empty()) || thread_id.size() > 128 ||
        !ranges::all_of(thread_id, [](char c) { return g_ascii_isalnum(c) || c == '-' || c == '_'; }))
        throw runtime_error("Invalid Codex project, thread ID or cursor.");
    Server server(cancelled, project);
    server.write_line(
        R"({"id":1,"method":"initialize","params":{"clientInfo":{"name":"temper","version":"1"},"capabilities":{"explicitGatewayOauth":true}}})");
    server.response(1);
    server.write_line(R"({"method":"initialized"})");
    server.write_line(query(project, thread_id, cursor));
    if (thread_id.empty())
        return server.response(2);
    // thread/read alone has no account, archive or project filters. Recheck
    // membership on the same connection every time, including refreshes.
    auto page = parse_list(server.response(2, true), project);
    if (!page.next.empty() || page.threads.size() != 1 || page.threads.front().id != thread_id)
        throw runtime_error("Could not confirm this conversation in the current account and project.");
    server.write_line(query(project, thread_id, {}, true));
    return server.response(3);
}
} // namespace temper::codex
