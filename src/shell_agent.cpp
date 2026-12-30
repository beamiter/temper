#include "shell_agent.hpp"
#include "history.hpp"
#include <fcntl.h>
#include <json-glib/json-glib.h>
#include <sstream>
#include <sys/wait.h>
#include <unistd.h>

namespace temper::agent {
using namespace std;
bool valid_command(string_view line) {
    if (line.size() > 4096 || !safe_history_text(line))
        return false;
    bool visible = false;
    for (auto p = line.data(); p != line.data() + line.size(); p = g_utf8_next_char(p)) {
        auto c = g_utf8_get_char(p);
        if (g_unichar_type(c) == G_UNICODE_FORMAT || !g_unichar_isprint(c))
            return false;
        visible |= !g_unichar_isspace(c);
    }
    return visible;
}

string warning(string_view line) {
    if (!valid_command(line))
        return "Enter one visible line with at most 4096 bytes and no control characters.";
    if (line.find_first_of(";&|><`$") != string_view::npos)
        return "Check for combined commands, substitutions and file redirection.";
    istringstream tokens{string(line)};
    for (string token; tokens >> token;) {
        auto base = token.substr(token.rfind('/') + 1);
        for (string_view word : {"sudo", "doas", "rm", "mv", "chmod", "chown", "dd", "mkfs", "reset", "clean",
                                 "curl", "wget", "ssh", "eval", "kill", "sh", "bash", "python", "reboot"})
            if (base == word)
                return "Check for file changes, network access, elevated permissions or scripts.";
    }
    return "Review every argument. Commands can change files and access the network.";
}

optional<Reply> parse(string_view json) {
    if (json.empty() || json.size() > 16384 || json.find('\0') != string_view::npos ||
        json.find("\\u0000") != string_view::npos || !g_utf8_validate(json.data(), json.size(), nullptr))
        return nullopt;
    g_autoptr(JsonParser) parser = json_parser_new();
#if JSON_CHECK_VERSION(1, 10, 0)
    json_parser_set_strict(parser, true);
#endif
    // JsonObject silently replaces duplicates. Count members during parsing.
    unsigned count = 0;
    g_signal_connect(parser, "object-member",
                     G_CALLBACK(+[](JsonParser *, JsonObject *, const char *, gpointer data) {
                         ++*static_cast<unsigned *>(data);
                     }),
                     &count);
    if (!json_parser_load_from_data(parser, json.data(), json.size(), nullptr) || count != 2)
        return nullopt;
    auto *root = json_parser_get_root(parser);
    if (!root || !JSON_NODE_HOLDS_OBJECT(root))
        return nullopt;
    auto *object = json_node_get_object(root);
    auto field = [object](const char *name) -> string {
        auto *node = json_object_get_member(object, name);
        return node && json_node_get_value_type(node) == G_TYPE_STRING ? json_node_get_string(node) : "";
    };
    auto action = field("action");
    if (action == "run") {
        auto command = field("command");
        if (valid_command(command))
            return Reply{command, {}};
    } else if (action == "done") {
        auto message = field("message");
        if (!message.empty())
            return Reply{{}, message};
    }
    return nullopt;
}

void Proposal::offer(const string &text) {
    reject();
    pending = valid_command(text);
    if (pending)
        command = text;
}
void Proposal::edit(const string &text) {
    if (pending) {
        ++revision;
        command = text;
    }
}
void Proposal::reject() {
    ++revision;
    pending = false;
    command.clear();
}
optional<Proposal::Review> Proposal::review() const {
    if (!pending || !valid_command(command))
        return nullopt;
    return Review{revision, command};
}
bool Proposal::consume(const Review &approved, bool ready) {
    if (!ready || !pending || approved.revision != revision || approved.command != command ||
        !valid_command(command))
        return false;
    reject();
    return true;
}

void Execution::drain() {
    constexpr size_t limit = 64 * 1024;
    char data[8192];
    for (int pass = 0; pass < 16; ++pass) {
        auto n = read(fd, data, sizeof(data));
        if (n <= 0)
            break;
        auto keep = min(size_t(n), limit - output.size());
        clipped |= keep < size_t(n);
        output.append(data, keep);
    }
}

void Execution::finish(string reason) {
    if (!child)
        return;
    if (timer)
        g_source_remove(timer);
    timer = 0;
    // Stop the process group while its leader is still unreaped.
    kill(-child, SIGKILL);
    int status = 0;
    pid_t waited;
    do {
        waited = waitpid(child, &status, 0);
    } while (waited < 0 && errno == EINTR);
    g_spawn_close_pid(child);
    child = 0;
    if (fd >= 0) {
        drain();
        close(fd);
        fd = -1;
    }
    if (!complete)
        return;
    if (reason.empty())
        reason = waited > 0 && WIFEXITED(status) ? "Exit " + to_string(WEXITSTATUS(status)) : "Terminated";
    if (clipped)
        reason += " · output truncated";
    g_autofree auto *text = g_utf8_make_valid(output.data(), output.size());
    auto callback = std::move(complete);
    callback(std::move(reason), text);
}

Execution::~Execution() {
    complete = {};
    stop();
}
void Execution::stop() {
    finish("Stopped");
}
bool Execution::poll() {
    drain();
    siginfo_t state{};
    if (waitid(P_PID, child, &state, WEXITED | WNOHANG | WNOWAIT) == 0 && state.si_pid == child) {
        timer = 0;
        finish({});
        return false;
    }
    if (g_get_monotonic_time() >= deadline) {
        timer = 0;
        finish("Stopped after 60 seconds");
        return false;
    }
    return true;
}

void Execution::start(const string &directory, const string &command, Callback callback) {
    if (child || !directory.starts_with('/') || !safe_history_text(directory) || !valid_command(command))
        return callback("Cannot run this command.", {});
    output.clear();
    clipped = false;
    complete = std::move(callback);
    const char *argv[] = {"/bin/sh", "-c", "--", command.c_str(), nullptr};
    g_auto(GStrv) environment = g_get_environ();
    for (auto name : {"OPENAI_API_KEY", "ANTHROPIC_API_KEY", "TEMPER_AI_API_KEY", "ENV", "BASH_ENV"})
        environment = g_environ_unsetenv(environment, name);
    auto ok = g_spawn_async_with_pipes_and_fds(
        directory.c_str(), argv, environment, GSpawnFlags(G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_CLOEXEC_PIPES),
        [](gpointer) {
            if (setpgid(0, 0) != 0 || dup2(STDOUT_FILENO, STDERR_FILENO) < 0)
                _exit(125);
        },
        nullptr, -1, -1, -1, nullptr, nullptr, 0, &child, nullptr, &fd, nullptr, nullptr);
    if (!ok) {
        child = 0;
        auto cb = std::move(complete);
        return cb("Could not start /bin/sh.", {});
    }
    if (fcntl(fd, F_SETFL, O_NONBLOCK) < 0) {
        close(fd);
        fd = -1;
        return finish("Unable to read command output.");
    }
    deadline = g_get_monotonic_time() + 60 * G_USEC_PER_SEC;
    timer = g_timeout_add(
        40, [](gpointer data) -> gboolean { return static_cast<Execution *>(data)->poll(); }, this);
}
} // namespace temper::agent
