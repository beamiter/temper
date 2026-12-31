#include "workspace_context.hpp"
#include "bounded_json.hpp"
#include "workspace_text.hpp"
#include "workspace_wire.hpp"
#include <algorithm>
#include <filesystem>
#include <set>
#include <stdexcept>

namespace temper::workspace {
namespace {
using namespace std;
using Parser = decltype(parse_bounded_object({}));
void check(bool valid, const char *why = "Unexpected Workspace response.") {
    if (!valid)
        throw runtime_error(why);
}
Parser parse(const string &s) {
    try {
        return parse_bounded_object(s);
    } catch (const runtime_error &) {
        throw runtime_error("Invalid or oversized Workspace data.");
    }
}
JsonObject *object(JsonNode *n) {
    check(n && JSON_NODE_HOLDS_OBJECT(n));
    return json_node_get_object(n);
}
JsonObject *child(JsonObject *o, const char *key) {
    return object(json_object_get_member(o, key));
}
JsonObject *variant(JsonObject *o, const char *name) {
    check(json_object_get_size(o) == 1);
    return child(o, name);
}
JsonArray *list(JsonObject *o, const char *key, unsigned limit) {
    auto *n = json_object_get_member(o, key);
    check(n && JSON_NODE_HOLDS_ARRAY(n));
    auto *a = json_node_get_array(n);
    check(json_array_get_length(a) <= limit);
    return a;
}
bool identifier(const string &s) {
    return !s.empty() && s.size() <= 128 && ranges::all_of(s, [](unsigned char c) {
        return g_ascii_isalnum(c) || c == '-' || c == '_' || c == '.' || c == ':';
    });
}
bool mission_id(const string &s) {
    return identifier(s) && s.find('.') == string::npos;
}
string str(JsonNode *n, size_t cap = 32768, bool multiline = false, bool optional = false) {
    check(n && json_node_get_value_type(n) == G_TYPE_STRING);
    string s = json_node_get_string(n);
    check((optional || !s.empty()) && s.size() <= cap && plain(s, multiline));
    return s;
}
string key(JsonObject *o, const char *k, size_t cap = 32768) {
    return str(json_object_get_member(o, k), cap);
}
bool directory(const string &s) {
    return s.size() <= 4096 && s.starts_with('/') && plain(s, false) &&
           filesystem::path(s).lexically_normal().string() == s;
}
bool version(int64_t v, bool zero = false) {
    // JSON-GLib saturates larger numbers to INT64_MAX. Never alias two revisions.
    return v < INT64_MAX && (zero ? v >= 0 : v > 0);
}
int64_t number(JsonObject *o, const char *name, bool zero = false) {
    auto *n = json_object_get_member(o, name);
    check(n && json_node_get_value_type(n) == G_TYPE_INT64);
    auto v = json_node_get_int(n);
    check(version(v, zero), "The saved Workspace revision is missing or unsupported.");
    return v;
}
bool flag(JsonObject *o, const char *name) {
    auto *n = json_object_get_member(o, name);
    check(n && json_node_get_value_type(n) == G_TYPE_BOOLEAN);
    return json_node_get_boolean(n);
}
// Decode the native source tuple without normalizing the opaque conversation ID.
string validate(const Task &t) {
    check(mission_id(t.project) && version(t.project_revision) && version(t.source_sequence, true) &&
          t.task_id.size() == 36 && g_uuid_string_is_valid(t.task_id.c_str()) &&
          ranges::none_of(t.task_id, [](unsigned char c) { return g_ascii_isupper(c); }) &&
          t.run_id.size() <= 256 && plain(t.run_id, false) &&
          (t.repository.empty() || directory(t.repository)));
    const char *run = t.run_id.c_str();
    while (*run && g_unichar_isspace(g_utf8_get_char(run)))
        run = g_utf8_next_char(run);
    check(*run);
    constexpr string_view prefix = "jterm:task:v1:";
    check(t.conversation.starts_with(prefix) && t.conversation.size() <= 32768 &&
          plain(t.conversation, false));
    auto parser = parse("{\"identity\":" + t.conversation.substr(prefix.size()) + "}");
    auto *root = object(json_parser_get_root(parser.get()));
    check(json_object_get_size(root) == 1);
    auto *parts = list(root, "identity", 3);
    check(json_array_get_length(parts) == 3);
    str(json_array_get_element(parts, 0));
    check(str(json_array_get_element(parts, 2), 36) == t.task_id);
    return str(json_array_get_element(parts, 1), 8192);
}
struct Reply {
    Parser owner;
    JsonObject *body;
    Reply(const string &wire, const char *tag) : owner(parse(wire)) {
        auto *response = variant(object(json_parser_get_root(owner.get())), "Reply");
        check(!json_object_has_member(response, "Err"),
              "Workspace declined the request. Reload the saved project and task.");
        body = variant(variant(response, "Ok"), tag);
    }
};
Reply call(const atomic_bool &cancelled, const char *command, const char *tag, const string &id,
           const Context *expected = nullptr) {
    if (cancelled)
        throw runtime_error("Cancelled.");
    g_autoptr(JsonNode) node = json_node_new(JSON_NODE_OBJECT);
    auto *o = json_object_new();
    json_node_take_object(node, o);
    auto *p = json_object_new();
    json_object_set_object_member(o, command, p);
    json_object_set_string_member(p, "id", id.c_str());
    if (expected) {
        const auto &t = expected->task;
        json_object_set_int_member(p, "expected_revision", expected->revision);
        json_object_set_string_member(p, "expected_cwd", expected->cwd.c_str());
        json_object_set_string_member(p, "expected_mission", t.project.c_str());
        json_object_set_int_member(p, "expected_mission_revision", t.project_revision);
        json_object_set_string_member(p, "expected_incarnation", t.run_id.c_str());
    }
    g_autofree char *data = json_to_string(node, false);
    auto wire = request(data, cancelled);
    if (cancelled)
        throw runtime_error("Cancelled.");
    return Reply(wire, tag);
}
string inspect(const Task &t, const atomic_bool &cancelled) {
    auto ns = validate(t);
    auto reply = call(cancelled, "InspectNative", "Native", t.conversation);
    auto *control = json_object_get_member(reply.body, "control");
    check(control && JSON_NODE_HOLDS_NULL(control));
    auto *n = child(reply.body, "snapshot");
    auto *task = child(n, "task");
    static const set<string> visible{
        "created",   "starting", "working",  "waiting_for_approval", "waiting_for_human", "ready_for_review",
        "completed", "failed",   "cancelled"};
    check(!flag(n, "ownership_locked") && key(n, "id") == t.conversation && key(n, "namespace", 8192) == ns &&
              key(n, "incarnation", 256) == t.run_id && key(task, "id", 36) == t.task_id &&
              number(n, "sequence", true) >= t.source_sequence && visible.contains(key(task, "status", 64)),
          "Task identity, ownership or run changed. Reload its project.");
    auto dir = key(task, "repo_root", 4096);
    check(directory(dir));
    return dir;
}

// The unreviewed fetch supplies a candidate revision. Publish nothing until
// Workspace has checked its project, run and every referenced source.
Context decode(const Task &t, const string &cwd, JsonObject *root) {
    auto *o = variant(root, "context");
    // v2 saves exactly these fields. Do not silently omit new evidence when
    // deciding whether two snapshots represent the same packet.
    check(json_object_get_size(o) == 7 && key(o, "conversation") == t.conversation);
    Context c;
    c.task = t;
    c.cwd = cwd;
    c.revision = number(o, "revision");
    size_t budget = 65536;
    auto text = [&](JsonObject *a, const char *k, size_t cap = 65536) {
        auto s = str(json_object_get_member(a, k), min(cap, budget), true, true);
        budget -= s.size();
        return s;
    };
    c.notes = {text(o, "goal"), text(o, "completed"), text(o, "remaining"), text(o, "constraints")};
    auto *items = list(o, "materials", 16);
    set<string> ids;
    for (unsigned i = 0; i < json_array_get_length(items); ++i) {
        auto *a = object(json_array_get_element(items, i));
        check(json_object_get_size(a) == 6);
        Material m;
        m.id = key(a, "id", 128);
        check(identifier(m.id) && ids.insert(m.id).second);
        m.kind = key(a, "kind", 24);
        static const set<string> kinds{"Note", "Diff", "Log", "ConversationExcerpt", "FileExcerpt"};
        check(kinds.contains(m.kind));
        m.label = text(a, "label", 256);
        m.text = text(a, "text");
        m.truncated = flag(a, "truncated");
        auto *source = json_object_get_member(a, "source");
        check(source);
        if (!JSON_NODE_HOLDS_NULL(source)) {
            auto *s = object(source);
            check(json_object_get_size(s) == 3);
            m.conversation = key(s, "conversation");
            m.event_id = key(s, "event_id", 512);
            m.revision = key(s, "revision", 256);
        }
        c.materials.push_back(std::move(m));
    }
    return c;
}
Context reviewed(const Context &candidate, const atomic_bool &cancelled) {
    auto reply = call(cancelled, "ReadReviewedContext", "Context", candidate.task.conversation, &candidate);
    auto confirmed = decode(candidate.task, candidate.cwd, reply.body);
    check(confirmed == candidate, "Materials changed. Reload and review the saved task again.");
    return confirmed;
}
} // namespace

vector<Mission> list_missions(const atomic_bool &cancelled) {
    if (cancelled)
        throw runtime_error("Cancelled.");
    Reply reply(request(R"("MissionList")", cancelled), "Missions");
    auto *missions = list(reply.body, "missions", 64);
    vector<Mission> out;
    set<string> ids;
    for (unsigned i = 0; i < json_array_get_length(missions); ++i) {
        if (cancelled)
            throw runtime_error("Cancelled.");
        auto *o = object(json_array_get_element(missions, i));
        Mission m;
        m.id = key(o, "id", 128);
        check(mission_id(m.id) && ids.insert(m.id).second);
        m.revision = number(o, "revision");
        m.title = str(json_object_get_member(o, "title"), 256, true);
        m.goal = str(json_object_get_member(o, "goal"), 16384, true);
        m.environment = str(json_object_get_member(o, "required_environment"), 512, true);
        auto *repos = list(o, "repositories", 16);
        for (unsigned j = 0; j < json_array_get_length(repos); ++j) {
            auto *repo = object(json_array_get_element(repos, j));
            Mission::Repository r;
            r.name = key(child(repo, "identity"), "full_name", 256);
            r.path = key(repo, "path", 4096);
            check(r.path.starts_with('/'));
            // Counts describe links only. Never use catalog data as an authorization
            // to read materials, a local path to open, or a task snapshot.
            r.runs = json_array_get_length(list(repo, "tasks", 32));
            m.repositories.push_back(std::move(r));
        }
        out.push_back(std::move(m));
    }
    return out;
}

vector<Task> list_tasks(const string &project, const atomic_bool &cancelled, int64_t expected_revision) {
    check(mission_id(project),
          "Use a saved mission ID with 1–128 letters, digits, hyphens, underscores or colons.");
    auto reply = call(cancelled, "ReadMission", "Mission", project);
    auto *mission = child(reply.body, "mission");
    check(key(mission, "id", 128) == project);
    auto revision = number(mission, "revision");
    check(!expected_revision || revision == expected_revision,
          "The mission changed. Refresh the mission list and select it again.");
    auto *repos = list(mission, "repositories", 16);
    vector<Task> out;
    for (unsigned i = 0; i < json_array_get_length(repos); ++i) {
        auto *repo = object(json_array_get_element(repos, i));
        string path;
        auto *label = json_object_get_member(repo, "path");
        if (label && json_node_get_value_type(label) == G_TYPE_STRING) {
            string value = json_node_get_string(label);
            if (directory(value))
                path = std::move(value);
        }
        // Mission task run links are unique within each repository.
        set<pair<string, string>> seen;
        auto *tasks = list(repo, "tasks", 32);
        for (unsigned j = 0; j < json_array_get_length(tasks); ++j) {
            auto *ref = object(json_array_get_element(tasks, j));
            Task task{project,
                      key(ref, "conversation"),
                      key(ref, "task_id", 36),
                      key(ref, "run_id", 256),
                      revision,
                      number(ref, "source_sequence", true),
                      path};
            validate(task);
            check(seen.emplace(task.conversation, task.run_id).second);
            out.push_back(std::move(task));
        }
    }
    return out;
}
Context load_context(const Task &t, const atomic_bool &cancelled) {
    auto cwd = inspect(t, cancelled);
    auto reply = call(cancelled, "ReadContext", "Context", t.conversation);
    auto c = decode(t, cwd, reply.body);
    return reviewed(c, cancelled);
}
void verify_context(const Context &before, const atomic_bool &cancelled) {
    check(version(before.revision) && directory(before.cwd));
    check(inspect(before.task, cancelled) == before.cwd, "Task directory changed. Reload its project.");
    reviewed(before, cancelled);
}
} // namespace temper::workspace
