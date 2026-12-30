#include "eva_plans.hpp"
#include "eva_reports.hpp"
#include "ui.hpp"
#include <algorithm>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>

namespace temper::plans {
using namespace std;
namespace {
constexpr size_t max_graph = 16 * 1024;
constexpr const char *roles[] = {"architect", "research",     "coding", "testing",
                                 "review",    "optimization", nullptr};

void require(bool ok, const char *why = "Invalid or stale plan data. Refresh the catalog.") {
    if (!ok)
        throw invalid_argument(why);
}
bool safe(const string &s, size_t limit, bool multiline = false) {
    if (s.empty() || s.size() > limit || !g_utf8_validate(s.data(), s.size(), nullptr))
        return false;
    bool content = false;
    for (auto p = s.c_str(); *p; p = g_utf8_next_char(p)) {
        auto c = g_utf8_get_char(p);
        if (multiline && (c == '\n' || c == '\t'))
            continue;
        if (!g_unichar_isprint(c) || g_unichar_type(c) == G_UNICODE_FORMAT || c == 0x2028 || c == 0x2029)
            return false;
        content |= !g_unichar_isspace(c);
    }
    return content;
}
bool identifier(const string &s) {
    return !s.empty() && s.size() <= 128 && ranges::all_of(s, [](unsigned char c) {
        return g_ascii_isalnum(c) || c == '_' || c == '-' || c == '.' || c == ':';
    });
}
bool hex(const string &s, size_t length) {
    return s.size() == length && s.find_first_not_of("0123456789abcdef") == string::npos;
}
JsonNode *member(JsonObject *o, const char *key) {
    return o ? json_object_get_member(o, key) : nullptr;
}
bool missing(JsonNode *n) {
    return !n || JSON_NODE_HOLDS_NULL(n);
}
JsonObject *object(JsonNode *n) {
    require(n && JSON_NODE_HOLDS_OBJECT(n));
    return json_node_get_object(n);
}
string value(JsonNode *n) {
    require(n && json_node_get_value_type(n) == G_TYPE_STRING);
    return json_node_get_string(n);
}
string field(JsonObject *o, const char *key) {
    return value(member(o, key));
}
string optional_text(JsonObject *o, const char *key) {
    auto *n = member(o, key);
    return missing(n) ? "" : value(n);
}
int64_t number(JsonObject *o, const char *key) {
    auto *n = member(o, key);
    require(n && json_node_get_value_type(n) == G_TYPE_INT64 && json_node_get_int(n) >= 0);
    return json_node_get_int(n);
}
bool flag(JsonObject *o, const char *key) {
    auto *n = member(o, key);
    require(n && json_node_get_value_type(n) == G_TYPE_BOOLEAN);
    return json_node_get_boolean(n);
}
vector<JsonNode *> elements(JsonObject *o, const char *key, size_t max) {
    auto *n = member(o, key);
    require(n && JSON_NODE_HOLDS_ARRAY(n));
    auto *a = json_node_get_array(n);
    require(json_array_get_length(a) <= max);
    vector<JsonNode *> items;
    for (guint i = 0; i < json_array_get_length(a); ++i)
        items.push_back(json_array_get_element(a, i));
    return items;
}
void put(JsonObject *o, const char *key, const string &s) {
    json_object_set_string_member(o, key, s.c_str());
}
string dump(JsonObject *o) {
    g_autoptr(JsonNode) node = json_node_new(JSON_NODE_OBJECT);
    json_node_set_object(node, o);
    return ui::take(json_to_string(node, false));
}
JsonObject *parse(const string &json, size_t limit) {
    require(!json.empty() && json.size() <= limit && json.find("\\u0000") == string::npos &&
                g_utf8_validate(json.data(), json.size(), nullptr),
            "Invalid or oversized plan or address.");
    g_autoptr(JsonParser) parser = json_parser_new();
#if JSON_CHECK_VERSION(1, 10, 0)
    json_parser_set_strict(parser, true);
#endif
    struct Keys {
        map<JsonObject *, set<string>> by_object;
        bool duplicate = false;
    } keys;
    g_signal_connect(parser, "object-member",
                     G_CALLBACK(+[](JsonParser *, JsonObject *o, const char *key, gpointer p) {
                         auto *seen = static_cast<Keys *>(p);
                         if (!seen->by_object[o].insert(key).second)
                             seen->duplicate = true;
                     }),
                     &keys);
    require(json_parser_load_from_data(parser, json.data(), json.size(), nullptr) && !keys.duplicate,
            "Expected a complete JSON object without duplicate fields.");
    return json_object_ref(object(json_parser_get_root(parser)));
}

void validate(const Graph &tasks) {
    require(!tasks.empty() && tasks.size() <= 32, "Enter between 1 and 32 tasks.");
    set<string> ids, resolved;
    for (const auto &task : tasks) {
        require(safe(task.id, 192) && safe(task.description, 4096, true),
                "Each task needs a visible ID and description within 192 and 4096 bytes respectively.");
        require(ids.insert(task.id).second, "Each task needs a unique ID.");
        require(find(begin(roles), end(roles) - 1, task.role) != end(roles) - 1,
                "Choose a supported task role.");
    }
    for (const auto &task : tasks) {
        set<string> seen;
        for (auto &id : task.dependencies)
            require(id != task.id && ids.contains(id) && seen.insert(id).second,
                    "Dependencies must name other tasks exactly once.");
    }
    while (resolved.size() < tasks.size()) {
        auto before = resolved.size();
        for (auto &task : tasks)
            if (ranges::all_of(task.dependencies, [&](auto &id) { return resolved.contains(id); }))
                resolved.insert(task.id);
        require(before < resolved.size(), "Circular dependency. Remove one of the links between tasks.");
    }
}
} // namespace

string encode(const Graph &tasks) {
    validate(tasks);
    g_autoptr(JsonObject) graph = json_object_new();
    json_object_set_int_member(graph, "schema_version", 1);
    auto *rows = json_array_new();
    json_object_set_array_member(graph, "tasks", rows);
    for (auto &task : tasks) {
        auto *row = json_object_new();
        put(row, "id", task.id);
        put(row, "role", task.role);
        put(row, "description", task.description);
        auto *deps = json_array_new();
        for (auto &dep : task.dependencies)
            json_array_add_string_element(deps, dep.c_str());
        json_object_set_array_member(row, "dependencies", deps);
        json_array_add_object_element(rows, row);
    }
    auto result = dump(graph);
    require(result.size() <= max_graph, "Keep the encoded plan within 16 KiB.");
    return result;
}

Graph decode(const string &json) {
    g_autoptr(JsonObject) root = parse(json, max_graph);
    require(json_object_get_size(root) == 2 && number(root, "schema_version") == 1);
    Graph result;
    for (auto *n : elements(root, "tasks", 32)) {
        auto *row = object(n);
        require(json_object_get_size(row) == 4);
        Task task{field(row, "id"), field(row, "role"), field(row, "description"), {}};
        for (auto *dep : elements(row, "dependencies", 32))
            task.dependencies.push_back(value(dep));
        result.push_back(move(task));
    }
    validate(result);
    return result;
}

namespace {
constexpr const char *states[]{"ready",  "blocked",   "in_flight", "completed",
                               "failed", "cancelled", "unknown"};

bool local(JsonObject *scope, const EvaContext &context) {
    auto host = field(scope, "host_id"), pane = field(scope, "pane_id");
    auto project = field(scope, "project_id");
    require(identifier(host) && identifier(pane) && identifier(project) && project == context.project_id);
    if (!missing(member(scope, "task_id")))
        require(identifier(field(scope, "task_id")));
    number(scope, "revision");
    auto fields = json_object_get_size(scope);
    require(fields == (member(scope, "task_id") ? 5u : 4u));
    return host == context.host_id && pane == context.pane_id;
}

string receiver_key(JsonObject *scope, const EvaContext &context) {
    require(!local(scope, context), "Choose a different receiving pane in this project.");
    // Stable key independent of JSON object member order.
    return field(scope, "host_id") + "/" + field(scope, "pane_id") + "/" + optional_text(scope, "task_id") +
           "/" + to_string(number(scope, "revision"));
}

vector<Session::Entry> catalog_entries(JsonObject *reply, const EvaContext &ctx) {
    vector<Session::Entry> entries;
    set<string> ids;
    for (auto *row : elements(reply, "plans", 16)) {
        auto *o = object(row);
        auto id = field(o, "plan_id"), label = field(o, "label"), state = field(o, "state");
        auto count = number(o, "node_count");
        require(identifier(id) && ids.insert(id).second && safe(label, 480) && count > 0 && count <= 32);
        bool here = local(object(member(o, "origin")), ctx);
        if (!missing(member(o, "control")))
            here = local(object(member(o, "control")), ctx);
        require(here && (state == "unstarted" || ranges::find(states, state) != end(states)));
        if (auto *counts = member(o, "counts"); !missing(counts)) {
            int total = 0;
            for (auto key : states) {
                auto n = number(object(counts), key);
                require(n <= count);
                total += int(n);
            }
            require(total == count);
        } else
            require(state == "unknown" && !flag(o, "retirable"));
        entries.push_back(
            {id, label + " · " + state + " · " + to_string(count) + (count == 1 ? " task" : " tasks"),
             size_t(count)});
    }
    return entries;
}

string evidence(JsonObject *item, const EvaContext &context, bool terminal) {
    auto op = optional_text(item, "operation_id"), state = field(item, "state");
    auto *proof = member(item, "proof");
    if (op.empty()) {
        require(missing(proof) && (state == "ready" || state == "blocked"));
        return {};
    }
    require(identifier(op));
    if (missing(proof)) {
        require(!terminal && state == "unknown");
        return "No owner report";
    }
    auto *p = object(proof), *origin = object(member(p, "origin"));
    local(origin, context);
    auto task = optional_text(p, "task_id"), owner = field(p, "owner_state");
    require(task.empty() || identifier(task));
    bool receipt = !missing(member(p, "receipt")), verified = false;
    if (receipt) {
        auto *r = object(member(p, "receipt"));
        require(field(r, "executor") == field(origin, "host_id") &&
                (task.empty() || field(r, "reference") == task));
        verified = flag(r, "verified");
    }
    require((state == "completed" && owner == "succeeded" && !task.empty() && verified) ||
            (state == "failed" && owner == "failed" && receipt) ||
            (state == "cancelled" && owner == "cancelled") ||
            (!terminal && state == "in_flight" && (owner == "dispatched" || owner == "running")) ||
            (!terminal && state == "unknown" && identifier(owner)));
    return field(origin, "host_id") + " · " + owner + " · report " + to_string(number(p, "report_revision")) +
           (verified ? " · verified receipt" : "");
}

string task_text(const Task &task) {
    auto result = task.id + "  ·  " + task.role;
    if (!task.dependencies.empty()) {
        result += "  ·  after";
        for (auto &dep : task.dependencies)
            result += " " + dep;
    }
    return result + "\n" + task.description + "\n";
}
} // namespace

Session::Session(EvaContext source, function<bool(JsonObject *)> transmit, bool recovery_supported,
                 bool reports_supported)
    : context(move(source)), send(move(transmit)),
      recovery_enabled(recovery_supported && identifier(context.project_id)),
      reports_enabled(reports_supported && recovery_enabled) {
}

string Session::address() const {
    g_autoptr(JsonObject) o = context.encode();
    return dump(o);
}
void Session::discard() {
    selected.clear();
    target.clear();
    text.clear();
    nodes.clear();
    digest.clear();
    retirement.clear();
    retention.clear();
    report.clear();
    retired.clear();
    kept = false;
    receiver.clear();
    expected_code.clear();
    transfer.clear();
    ticket.clear();
    request_id.clear();
    recovered.clear();
    expires = offset = 0;
    ++generation;
}
void Session::fail(const string &reason) {
    discard();
    entries.clear();
    ready = false;
    pending.clear();
    message = reason;
}
void Session::request(const char *type, JsonObject *body) {
    if (!body)
        body = json_object_new();
    put(body, "type", type);
    json_object_set_object_member(body, "context", context.encode());
    // Any intervening request consumes a prepared retention review.
    retention.clear();
    report.clear();
    pending = type;
    ++generation;
    deadline = g_get_monotonic_time() + 15 * G_USEC_PER_SEC;
    if (!send(body))
        fail("Connection unavailable. Reopen project plans.");
}
void Session::refresh() {
    if (busy())
        return;
    fail("Loading project plans…");
    request("plan_catalog");
}
void Session::create(const Graph &tasks) {
    require(ready && !busy(), "Refresh the catalog before saving.");
    auto graph = encode(tasks);
    discard();
    auto *body = json_object_new();
    put(body, "plan_json", graph);
    message = "Saving the reviewed plan…";
    request("plan_create", body);
}
void Session::review(const string &id) {
    auto it = ranges::find(entries, id, &Entry::id);
    require(ready && !busy() && it != entries.end(), "Select a current plan from the catalog.");
    discard();
    target = it->id;
    auto *body = json_object_new();
    put(body, "plan_id", target);
    message = "Reading the plan and its evidence…";
    request("plan_review", body);
}
bool Session::can_retire() const {
    return !busy() && ready && !selected.empty() && !retirement.empty();
}
bool Session::can_seal() const {
    return reports_enabled && ready && !busy() && !selected.empty() && !nodes.empty() &&
           ranges::all_of(nodes, [](const Node &n) { return n.state == "completed"; });
}

void Session::change(const char *type, const char *key, const string &value) {
    auto *body = json_object_new();
    put(body, "plan_id", selected);
    if (key)
        put(body, key, value);
    request(type, body);
}
void Session::seal() {
    require(can_seal(), "Review a completed plan before sealing its report.");
    message = "Sealing the reviewed report…";
    change("plan_report_seal", "evidence_digest", digest);
}
void Session::preview_retention() {
    require(can_seal() && can_retire(), "Review a completed, retirable plan first.");
    message = "Checking the sealed report and retirement evidence…";
    change("plan_report_retention_preview", nullptr, {});
}
void Session::retire() {
    require(can_retire(), "Review a retirable plan first.");
    message = "Retiring the reviewed plan without a retained report…";
    change("plan_retire", "digest", retirement);
}
void Session::retire_retaining(const string &approval) {
    require(can_seal() && can_retire() && !retention.empty() && approval == retention,
            "Review the exact report and retirement again.");
    message = "Retiring the plan and retaining report access…";
    change("plan_retire_retaining_report", "retention_digest", retention);
}

bool Session::change_reply(JsonObject *reply, const string &type, const string &status) {
    if (optional_text(reply, "plan_id") != selected)
        return false;
    bool plain = pending == "plan_retire";
    bool preview = pending == "plan_report_retention_preview";
    bool seal = pending == "plan_report_seal";
    if (preview && type == "plan_report_retention_review") {
        auto archive = field(reply, "report_digest");
        auto approval = field(reply, "retention_digest");
        require(field(reply, "retirement_digest") == retirement && hex(archive, 64) && hex(approval, 64),
                "The retirement or report changed. Refresh and review again.");
        pending.clear();
        report = move(archive);
        retention = move(approval);
        message = "Retention reviewed. Check both digests before confirming.";
        return true;
    }
    if (plain) {
        if (type != "plan_result")
            return false;
    } else {
        if (type == "plan_result" && status == "operator_plan_report_only") {
            fail("This coordinator only permits the operator to manage reports.");
            return true;
        }
        const char *expected = seal ? "seal" : preview ? "preview_retention" : "retire_retaining";
        if (type != "plan_report_change_result" || optional_text(reply, "action") != expected)
            return false;
    }
    require(!status.empty());
    if (seal && status == "plan_report_sealed") {
        pending.clear();
        message = "Report sealed. Preview retention to keep access after retirement.";
    } else if ((plain && status == "plan_retired") ||
               (pending == "plan_retire_retaining_report" && status == "plan_retired_report_retained")) {
        auto id = selected;
        fail("Plan retired. Refreshing the catalog…");
        retired = move(id);
        kept = !plain;
        request("plan_catalog");
    } else if (preview && status == "plan_report_not_found") {
        pending.clear();
        message = "Seal this plan’s report first, then preview retention.";
    } else {
        fail("Plan update failed · " + status + ". Refresh and review again.");
    }
    return true;
}
void Session::offer(const string &address) {
    require(!busy() && !selected.empty(), "Review a plan before creating a code.");
    g_autoptr(JsonObject) other = parse(address, 2048);
    receiver = receiver_key(other, context);
    transfer.clear();
    expires = 0;
    auto *body = json_object_new();
    put(body, "plan_id", selected);
    put(body, "evidence_digest", digest);
    json_object_set_object_member(body, "receiver", json_object_ref(other));
    message = "Requesting a one-use transfer code…";
    request("plan_transfer_export", body);
}
void Session::claim(const string &code) {
    require(ready && !busy() && hex(code, 32), "Enter a 32-character lowercase transfer code.");
    discard();
    expected_code = code;
    auto *body = json_object_new();
    put(body, "code", code);
    message = "Claiming plan control…";
    request("plan_transfer_claim", body);
}
void Session::export_recovery() {
    recovery_request("plan_recovery_export");
}
void Session::cancel_recovery() {
    recovery_request("plan_recovery_cancel");
}
void Session::claim_recovery(const string &code) {
    require(hex(code, 32), "Enter a 32-character lowercase hexadecimal recovery code.");
    recovery_request("plan_recovery_claim", code);
}
void Session::recovery_request(const char *type, const string &code) {
    require(recovery_enabled, "This connection does not support project recovery.");
    require(ready && !busy(), "Wait for the project catalog to load.");
    require(!code.empty() || !selected.empty(), "Review a plan before managing its recovery code.");
    g_autofree char *id = g_uuid_string_random();
    request_id = id;
    auto *body = json_object_new();
    put(body, "request_id", request_id);
    if (code.empty()) {
        // The coordinator stores only the digest. A fresh review can revoke
        // a lost ticket without requiring its plaintext or a receiving pane.
        ticket.clear();
        put(body, "plan_id", selected);
        put(body, "evidence_digest", digest);
        message = "Updating the recovery code…";
    } else {
        put(body, "code", code);
        message = "Requesting plan control…";
    }
    request(type, body);
}
bool Session::recovery_reply(JsonObject *reply, const string &type) {
    if (!recovery_enabled || !pending.starts_with("plan_recovery_") || request_id.empty() ||
        optional_text(reply, "request_id") != request_id)
        return false;
    auto action = pending.substr(sizeof("plan_recovery_") - 1);
    auto plan = optional_text(reply, "plan_id");
    if (action != "claim" && plan != selected)
        return false;
    if (type == "plan_recovery_offer") {
        if (action != "export")
            return false;
        auto code = field(reply, "code");
        require(json_object_get_size(reply) == 5 && hex(code, 32));
        ticket = code;
        message = "Recovery code created. Save it privately before leaving this review.";
    } else {
        if (optional_text(reply, "action") != action)
            return false;
        auto status = field(reply, "status");
        require(identifier(status));
        if (status == "plan_recovered") {
            require(action == "claim" && identifier(plan));
            fail("Plan recovered. Refreshing the catalog…");
            recovered = plan;
            request("plan_catalog");
            return true;
        }
        if (status == "plan_recovery_cancelled") {
            require(action == "cancel");
            message = "Recovery code revoked.";
        } else if (status == "plan_recovery_owner_connected")
            message = "The original host is still connected. Close it and try again.";
        else if (status == "plan_recovery_unavailable")
            message = "Recovery unavailable. Check the project and use an unused recovery code.";
        else if (status == "desktop_locked_or_unknown")
            message = "Unlock the desktop and try again.";
        else {
            fail("Recovery request failed · " + status + ". Refresh and review the plan again.");
            return true;
        }
    }
    pending.clear();
    request_id.clear();
    return true;
}
void Session::proof() {
    auto *body = json_object_new();
    put(body, "plan_id", target);
    put(body, "digest", digest);
    json_object_set_int_member(body, "offset", offset);
    request("plan_proof_read", body);
}
void Session::view(JsonObject *reply) {
    auto graph = decode(field(reply, "plan_json"));
    auto it = ranges::find(entries, target, &Entry::id);
    digest = field(reply, "evidence_digest");
    if (!missing(member(reply, "retirement_digest"))) {
        retirement = field(reply, "retirement_digest");
        require(hex(retirement, 64));
    }
    require(it != entries.end() && it->count == graph.size() && hex(digest, 64));
    set<string> ids;
    for (auto *raw : elements(reply, "nodes", 32)) {
        auto *item = object(raw);
        Node node{field(item, "node_id"), field(item, "state"), optional_text(item, "operation_id")};
        require(ids.insert(node.id).second && ranges::find(states, node.state) != end(states));
        nodes.push_back(move(node));
    }
    require(graph.size() == nodes.size());
    for (auto &task : graph) {
        auto n = ranges::find(nodes, task.id, &Node::id);
        require(n != nodes.end());
        text += n->state + "  ·  " + task_text(task) + "\n";
    }
    proof();
}
void Session::page(JsonObject *reply) {
    auto items = elements(reply, "nodes", 8);
    require(field(reply, "digest") == digest && number(reply, "offset") == int64_t(offset) &&
            !items.empty() && items.size() <= nodes.size() - offset);
    for (auto *n : items) {
        auto *o = object(n);
        const auto &node = nodes[offset++];
        require(node.id == field(o, "node_id") && node.state == field(o, "state") &&
                node.operation == optional_text(o, "operation_id"));
        auto details = evidence(o, context, !retirement.empty());
        if (!details.empty())
            text += node.id + " · " + details + "\n";
    }
    if (offset < nodes.size()) {
        require(number(reply, "next_offset") == int64_t(offset));
        return proof();
    }
    require(missing(member(reply, "next_offset")));
    selected = target;
    pending.clear();
    message = "Reviewed " + selected;
}

bool Session::tick() {
    auto now = g_get_monotonic_time();
    if (busy() && now >= deadline) {
        fail("No reply. Refresh the catalog to check the current state.");
        return true;
    }
    if (expires && now >= expires) {
        transfer.clear();
        expires = 0;
        message = "Code expired. Create a new one if needed.";
        return true;
    }
    return false;
}

bool Session::observe(JsonObject *reply) try {
    auto type = optional_text(reply, "type");
    if (!type.starts_with("plan_"))
        return false;
    // plan_result has no context on the v1 wire. It can end an outstanding
    // request, never provide evidence or authorize a control transfer.
    if ((type != "plan_result" || member(reply, "context")) && !context.matches(reply))
        return false;
    auto status = optional_text(reply, "status");
    if (!status.empty())
        require(identifier(status));
    if (type == "plan_recovery_offer" || type == "plan_recovery_result") {
        if (!recovery_reply(reply, type))
            return false;
    } else if (type == "plan_control_transferred") {
        auto id = field(reply, "plan_id");
        if (ranges::find(entries, id, &Entry::id) == entries.end())
            return false;
        receiver_key(object(member(reply, "receiver")), context);
        fail("Plan control moved to another pane. Refresh the catalog.");
    } else if (pending == "plan_retire" || pending == "plan_retire_retaining_report" ||
               pending == "plan_report_seal" || pending == "plan_report_retention_preview") {
        if (!change_reply(reply, type, status))
            return false;
    } else if (pending == "plan_catalog" && type == "plan_catalog") {
        entries = catalog_entries(reply, context);
        ready = true;
        pending.clear();
        message = entries.empty() ? "No plans in this pane." : "Select a plan to review its tasks.";
        if (!retired.empty()) {
            message = ranges::find(entries, retired, &Entry::id) != entries.end()
                          ? "Plan still listed. Refresh and review it again."
                          : "Retired " + retired + (kept ? " · report retained in Saved reports." : ".");
            retired.clear();
            kept = false;
        } else if (!recovered.empty()) {
            message = ranges::find(entries, recovered, &Entry::id) == entries.end()
                          ? "Recovered plan missing from this catalog. Refresh to check again."
                          : "Recovered plan " + recovered + ". Review it in Plans.";
            recovered.clear();
        }
    } else if (pending == "plan_catalog" && type == "plan_catalog_result")
        fail("Catalog unavailable · " + status);
    else if (pending == "plan_create" && type == "plan_result") {
        if (status == "plan_saved" && identifier(optional_text(reply, "plan_id"))) {
            pending.clear();
            refresh();
        } else
            fail("Could not save plan · " + status);
    } else if ((pending == "plan_review" || pending == "plan_proof_read") &&
               optional_text(reply, "plan_id") == target) {
        if (type == "plan_result")
            fail("Review unavailable · " + status);
        else if (pending == "plan_review" && type == "plan_view")
            view(reply);
        else if (pending == "plan_proof_read" && type == "plan_proof_page")
            page(reply);
        else
            return false;
    } else if (pending == "plan_transfer_export" && type == "plan_transfer_offer" &&
               field(reply, "plan_id") == selected &&
               receiver_key(object(member(reply, "receiver")), context) == receiver) {
        auto ms = number(reply, "expires_in_ms");
        if (status != "plan_transfer_offered")
            fail("Could not create code · " + status);
        else {
            transfer = field(reply, "code");
            require(hex(transfer, 32) && ms > 0 && ms <= 300000);
            expires = g_get_monotonic_time() + ms * 1000;
            pending.clear();
            message = "One-use code · expires in " + to_string((ms + 999) / 1000) + " s";
        }
    } else if (pending == "plan_transfer_claim" && type == "plan_transfer_result" &&
               field(reply, "code") == expected_code) {
        if (status == "plan_transfer_claimed" && identifier(optional_text(reply, "plan_id"))) {
            pending.clear();
            refresh();
        } else
            fail("Could not claim plan · " + status);
    } else
        return false;
    ++generation;
    return true;
} catch (const exception &e) {
    fail(e.what());
    return true;
}

namespace {
using namespace ui;

string entry_text(GtkWidget *entry) {
    return gtk_editable_get_text(GTK_EDITABLE(entry));
}
GtkWidget *field_entry(GtkWidget *parent, const char *hint) {
    auto *w = add(parent, expand(gtk_entry_new()));
    gtk_entry_set_placeholder_text(GTK_ENTRY(w), hint);
    return w;
}
GtkWidget *note(GtkWidget *parent, const string &message) {
    auto *w = add(parent, label(message, "muted"));
    gtk_label_set_ellipsize(GTK_LABEL(w), PANGO_ELLIPSIZE_NONE);
    gtk_label_set_wrap(GTK_LABEL(w), true);
    gtk_label_set_wrap_mode(GTK_LABEL(w), PANGO_WRAP_WORD_CHAR);
    return w;
}
GtkWidget *reader(GtkWidget *parent, const string &text = {}) {
    auto *view = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(view), false);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_WORD_CHAR);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)), text.c_str(), -1);
    add(parent, scroll(view));
    return view;
}

struct Panel : enable_shared_from_this<Panel> {
    shared_ptr<EvaChannel> channel;
    Session session;
    GtkWindow *window{};
    GtkWidget *list{}, *detail{}, *draft{}, *save{}, *status{}, *refresh{}, *offer{}, *receiver{}, *code{},
        *claim{}, *claim_button{}, *plan_name{};
    GtkWidget *recovery_plan{}, *issue{}, *revoke{}, *saved{}, *recovery_input{}, *recover{};
    GtkWidget *reports{}, *seal{}, *preview{}, *retain{}, *retire{}, *review_title{};
    bool closed = false;
    struct Row {
        GtkWidget *box, *id, *role, *description, *deps;
    };
    vector<Row> rows;

    explicit Panel(shared_ptr<EvaChannel> channel)
        : channel(channel),
          session(
              channel->context(), [channel](JsonObject *body) { return channel->send(body); },
              channel->extended(), channel->reports()) {}

    void say(const string &s) { gtk_label_set_text(GTK_LABEL(status), s.c_str()); }
    void attempt(Action fn) {
        if (closed)
            return;
        try {
            fn();
            render();
        } catch (const exception &e) {
            say(e.what());
        }
    }
    void render() {
        if (closed)
            return;
        auto ready = session.loaded() && !session.busy();
        gtk_widget_set_sensitive(refresh, !session.busy());
        gtk_widget_set_sensitive(save, ready);
        gtk_widget_set_sensitive(claim_button, ready);
        gtk_widget_set_sensitive(offer, ready && !session.reviewed().empty());
        auto target = session.reviewed().empty() ? "Review a plan before offering control."
                                                 : "Transfer plan " + session.reviewed();
        gtk_label_set_text(GTK_LABEL(plan_name), target.c_str());
        gtk_label_set_text(GTK_LABEL(code), session.code().c_str());
        if (session.recovery_supported()) {
            auto plan = session.reviewed();
            gtk_label_set_text(GTK_LABEL(recovery_plan),
                               plan.empty() ? "Review a plan in Plans to create or revoke its code."
                                            : ("Reviewed plan · " + plan).c_str());
            gtk_widget_set_sensitive(issue, ready && !plan.empty());
            gtk_widget_set_sensitive(revoke, ready && !plan.empty());
            gtk_label_set_text(GTK_LABEL(saved), session.recovery_code().c_str());
            visible(saved, !session.recovery_code().empty());
            gtk_widget_set_sensitive(recovery_input, ready);
            gtk_widget_set_sensitive(recover, ready && hex(entry_text(recovery_input), 32));
        }
        string reviewed = session.reviewed().empty() ? "Select a plan to inspect its tasks and evidence."
                                                     : "Reviewed plan  ·  " + session.reviewed();
        gtk_label_set_text(GTK_LABEL(review_title), reviewed.c_str());
        gtk_widget_set_tooltip_text(review_title, reviewed.c_str());
        bool approved = !session.retention_digest().empty();
        visible(retire, session.can_retire() && !approved);
        if (reports) {
            gtk_widget_set_sensitive(reports, !session.busy());
            visible(seal, session.can_seal() && !approved);
            visible(preview, session.can_seal() && session.can_retire() && !approved);
            visible(retain, approved);
        }
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(detail)),
                                 session.reviewed().empty() ? "" : session.detail().c_str(), -1);
        clear(list);
        for (auto &item : session.catalog()) {
            auto *line = add(list, row());
            auto *summary = add(line, expand(column(2)));
            add(summary, label(item.label));
            add(summary, label(item.id, "caption"));
            auto *open =
                add(line,
                    button("Review", [self = shared_from_this(), id = item.id, version = session.version()] {
                        if (version == self->session.version())
                            self->attempt([&] { self->session.review(id); });
                    }));
            gtk_widget_set_sensitive(open, ready);
        }
        say(session.status());
    }

    void add_row() {
        if (rows.size() >= 32)
            return say("A plan supports up to 32 tasks.");
        auto *box = add(draft, column(4));
        auto *line = add(box, row());
        auto *id = field_entry(line, "Task ID");
        auto *role = add(line, gtk_drop_down_new_from_strings(roles));
        gtk_drop_down_set_selected(GTK_DROP_DOWN(role), 2);
        auto *deps = field_entry(line, "Prerequisite IDs, separated by commas");
        add(line, icon("edit-delete-symbolic", "Remove task", [self = shared_from_this(), box] {
                erase_if(self->rows, [box](auto &row) { return row.box == box; });
                gtk_box_remove(GTK_BOX(self->draft), box);
            }));
        auto *description = field_entry(box, "Task description");
        rows.push_back({box, id, role, description, deps});
        gtk_widget_grab_focus(id);
    }
    Graph read() const {
        Graph graph;
        for (auto &row : rows) {
            auto index = gtk_drop_down_get_selected(GTK_DROP_DOWN(row.role));
            require(index < size(roles) - 1, "Choose a task role.");
            Task task{entry_text(row.id), roles[index], entry_text(row.description), {}};
            require(task.id.find(',') == string::npos, "Use a task ID without commas.");
            auto deps = entry_text(row.deps);
            require(!deps.ends_with(','), "Remove the trailing comma in dependencies.");
            istringstream input(deps);
            for (string dep; getline(input, dep, ',');)
                task.dependencies.emplace_back(g_strstrip(dep.data()));
            graph.push_back(move(task));
        }
        return graph;
    }

    void confirm(const string &title, const string &body, const string &action, Action submit) {
        if (closed || session.busy())
            return;
        auto *box = pad(column(10), 14);
        auto *prompt = dialog(window, title.c_str(), 610, 420, box);
        // A queued button activation can outlive a dismissed confirmation.
        auto open = make_shared<bool>(true);
        connect(GTK_WIDGET(prompt), "unmap", [open] { *open = false; });
        reader(box, body);
        add(box, label("No tasks will start.", "muted"));
        auto *buttons = add(box, row());
        auto *cancel = add(buttons, button("Cancel", [prompt, open] {
                               if (*open)
                                   gtk_window_destroy(prompt);
                           }));
        add(buttons,
            button(action, [self = shared_from_this(), version = session.version(), prompt, open, submit] {
                if (!*open || self->closed)
                    return;
                *open = false;
                gtk_window_destroy(prompt);
                if (self->closed)
                    return;
                if (version != self->session.version())
                    return self->say("The project changed. Review again.");
                self->attempt(submit);
            }));
        gtk_window_present(prompt);
        gtk_widget_grab_focus(cancel);
    }

    string review_summary() const {
        return "Project  " + channel->context().project_id + "\nPlan  " + session.reviewed() + "\nPane  " +
               channel->context().pane_id + "\n\n";
    }
    void build_retirement(GtkWidget *catalog) {
        auto self = shared_from_this();
        auto *actions = add(catalog, row());
        if (channel->reports()) {
            seal = add(actions, button("Seal report…", [self] {
                           if (!self->session.can_seal())
                               return;
                           self->confirm(
                               "Seal completed plan report?",
                               self->review_summary() +
                                   "Save an immutable copy of this completed plan and its verified evidence "
                                   "on the coordinator. The plan remains active.\n\nEvidence digest\n" +
                                   self->session.evidence_digest() + "\n\n" + self->session.detail(),
                               "Seal report", [self] { self->session.seal(); });
                       }));
            preview =
                add(actions, button(
                                 "Preview retention",
                                 [self] { self->attempt([&] { self->session.preview_retention(); }); },
                                 "Check the sealed report before retiring this plan and keeping access"));
            retain = add(actions, button("Retire and keep report…", [self] {
                             auto approval = self->session.retention_digest();
                             if (approval.empty())
                                 return;
                             self->confirm(
                                 "Retire plan and keep report access?",
                                 self->review_summary() +
                                     "Permanently retire the active plan and release its task evidence. Keep "
                                     "read access to the sealed report for this pane in this project.\n\n"
                                     "Report digest\n" +
                                     self->session.report_digest() + "\n\nRetention approval\n" + approval +
                                     "\n\nRetirement digest\n" + self->session.retirement_digest() + "\n\n" +
                                     self->session.detail(),
                                 "Retire and keep report",
                                 [self, approval] { self->session.retire_retaining(approval); });
                         }));
        }
        add(actions, expand(row()));
        retire = add(actions, button("Retire plan…", [self] {
                         if (!self->session.can_retire() || !self->session.retention_digest().empty())
                             return;
                         self->confirm(
                             "Retire plan without retaining report access?",
                             self->review_summary() +
                                 "This permanently removes the plan from the active catalog and releases "
                                 "its task evidence. This pane will not retain report access. "
                                 "Pending transfers and plan recovery codes will stop working.\n\n"
                                 "Retirement digest\n" +
                                 self->session.retirement_digest() + "\n\n" + self->session.detail(),
                             "Retire without report", [self] { self->session.retire(); });
                     }));
    }

    void build_recovery(GtkWidget *page) {
        auto self = shared_from_this();
        add(page, label("Keep access after disconnecting", "heading"));
        recovery_plan = note(page, "");
        note(page, "Save the one-use code privately. It survives restarts, but Temper only shows it "
                   "during this review. Creating another code replaces the old one.");
        auto *buttons = add(page, row());
        issue =
            add(buttons, button("Create recovery code", [self] {
                    self->confirm("Create a recovery code?",
                                  "Plan " + self->session.reviewed() + "\n\n" + self->session.address() +
                                      "\n\nAnyone with this code in the same project can take control after "
                                      "this host disconnects. Creating a code invalidates the previous one.",
                                  "Issue code", [self] { self->session.export_recovery(); });
                }));
        revoke = add(buttons, button("Revoke recovery code", [self] {
                         self->confirm("Revoke the recovery code?",
                                       "Plan " + self->session.reviewed() + "\n\n" + self->session.address() +
                                           "\n\nAny saved recovery code for this plan will stop working.",
                                       "Revoke code", [self] { self->session.cancel_recovery(); });
                     }));
        saved = add(page, label("", "monospace"));
        gtk_label_set_selectable(GTK_LABEL(saved), true);
        add(page, gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
        add(page, label("Recover a plan in this pane", "heading"));
        note(page, "Use the 32-character lowercase hexadecimal code after the original host disconnects. "
                   "Both panes must belong to the same project.");
        auto *form = add(page, row());
        recovery_input = field_entry(form, "Recovery code");
        gtk_entry_set_visibility(GTK_ENTRY(recovery_input), false);
        recover = add(form, button("Recover plan", [self] {
                          if (self->closed)
                              return;
                          auto token = entry_text(self->recovery_input);
                          if (!hex(token, 32))
                              return self->say("Enter a 32-character lowercase hexadecimal recovery code.");
                          self->confirm("Recover plan control?",
                                        "Use this code once to move control to the following pane. "
                                        "The coordinator will invalidate any pending transfer.\n\n" +
                                            self->session.address(),
                                        "Take control", [self, token] {
                                            require(entry_text(self->recovery_input) == token,
                                                    "The code changed. Review again.");
                                            gtk_editable_set_text(GTK_EDITABLE(self->recovery_input), "");
                                            self->session.claim_recovery(token);
                                        });
                      }));
        connect(recovery_input, "changed", [self] {
            if (!self->closed)
                gtk_widget_set_sensitive(self->recover, self->session.loaded() && !self->session.busy() &&
                                                            hex(entry_text(self->recovery_input), 32));
        });
    }

    void build(GtkWindow *parent) {
        auto self = shared_from_this();
        auto *body = pad(column(12), 16);
        window = dialog(parent, "Shared Eva · Project plans", 700, 560, body);
        auto *bar = add(body, row());
        add(bar, expand(label("Project plans", "title")));
        if (channel->reports())
            reports = add(bar, button("Saved reports", [self] {
                              if (!self->closed && !self->session.busy())
                                  eva_reports(self->window, self->channel);
                          }));
        refresh = add(bar, button("Refresh", [self] { self->attempt([&] { self->session.refresh(); }); }));
        add(bar, button("Close", [self] { gtk_window_destroy(self->window); }));
        // A focused GtkNotebook can consume Escape before ui::dialog receives it.
        auto *keys = gtk_event_controller_key_new();
        gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
        g_signal_connect(keys, "key-pressed",
                         G_CALLBACK(+[](GtkEventControllerKey *, guint key, guint, GdkModifierType,
                                        GtkWindow *window) -> gboolean {
                             if (key != GDK_KEY_Escape)
                                 return false;
                             gtk_window_destroy(window);
                             return true;
                         }),
                         window);
        gtk_widget_add_controller(GTK_WIDGET(window), keys);
        auto *book = add(body, expand(gtk_notebook_new(), true));
        auto page = [&](const char *name) {
            auto *content = pad(column(10), 12);
            gtk_notebook_append_page(GTK_NOTEBOOK(book), content, gtk_label_new(name));
            return content;
        };
        auto *catalog = page("Plans");
        list = column(8);
        add(catalog, scroll(list));
        review_title = add(catalog, label("", "caption"));
        detail = reader(catalog);
        build_retirement(catalog);
        auto *author = page("Author");
        add(author, label("Use a unique task ID. Dependencies can refer to any other row.", "muted"));
        draft = column(14);
        add(author, scroll(draft));
        auto *actions = add(author, row());
        add(actions, button("Add task", [self] { self->add_row(); }));
        save = add(actions, button("Review plan", [self] {
                       self->attempt([self] {
                           auto graph = self->read();
                           auto json = encode(graph);
                           g_autoptr(JsonNode) root = json_from_string(json.c_str(), nullptr);
                           self->confirm("Review dependency plan", take(json_to_string(root, true)),
                                         "Save plan", [self, graph] {
                                             require(self->read() == graph,
                                                     "The draft changed. Review it again.");
                                             self->session.create(graph);
                                         });
                       });
                   }));
        add_row();

        auto *transfer = page("Transfer");
        add(transfer, label("Receive control in this pane", "heading"));
        auto *address = add(transfer, row());
        auto *here = field_entry(address, "This pane’s address");
        gtk_editable_set_editable(GTK_EDITABLE(here), false);
        gtk_editable_set_text(GTK_EDITABLE(here), session.address().c_str());
        add(address, button("Copy address", [self, here] { copy(here, self->session.address()); }));
        auto *claim_row = add(transfer, row());
        claim = field_entry(claim_row, "One-use code from the controlling pane");
        claim_button =
            add(claim_row, button("Claim control", [self] {
                    auto token = entry_text(self->claim);
                    if (!hex(token, 32))
                        return self->say("Enter a 32-character lowercase hexadecimal code.");
                    self->confirm("Claim plan control?",
                                  "Receive this plan in the current pane.\n\n" + self->session.address(),
                                  "Claim plan", [self, token] {
                                      require(entry_text(self->claim) == token,
                                              "The code changed. Review again.");
                                      gtk_editable_set_text(GTK_EDITABLE(self->claim), "");
                                      self->session.claim(token);
                                  });
                }));
        add(transfer, gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
        add(transfer, label("Offer control to another pane in this project", "heading"));
        plan_name = add(transfer, label("", "caption"));
        auto *send_row = add(transfer, row());
        receiver = field_entry(send_row, "Paste the receiving pane’s address");
        offer = add(send_row, button("Create code", [self] {
                        self->attempt([self] {
                            auto address = entry_text(self->receiver);
                            g_autoptr(JsonObject) parsed = parse(address, 2048);
                            self->confirm("Offer plan control?",
                                          "Plan " + self->session.reviewed() + "\n\nReceiving pane\n" +
                                              dump(parsed) +
                                              "\n\nGive the one-use code only to this pane. Control moves "
                                              "when the receiver claims it.",
                                          "Issue code", [self, address] {
                                              require(entry_text(self->receiver) == address,
                                                      "The address changed. Review again.");
                                              self->session.offer(address);
                                          });
                        });
                    }));
        code = add(transfer, label(""));
        gtk_label_set_selectable(GTK_LABEL(code), true);
        if (session.recovery_supported())
            build_recovery(page("Recovery"));
        status = note(body, "");
        connect(GTK_WIDGET(window), "unrealize", [self] { self->closed = true; });
        gtk_window_present(window);
    }
};
} // namespace
} // namespace temper::plans

namespace temper {
void eva_plans(GtkWindow *parent, std::shared_ptr<EvaChannel> channel) {
    if (!channel || !channel->active() || channel->context().project_id.empty())
        return;
    constexpr auto key = "temper-eva-plans";
    auto *windows = gtk_window_get_toplevels();
    for (guint i = 0; i < g_list_model_get_n_items(windows); ++i) {
        g_autoptr(GtkWindow) existing = GTK_WINDOW(g_list_model_get_item(windows, i));
        if (gtk_window_get_transient_for(existing) == parent && g_object_get_data(G_OBJECT(existing), key)) {
            gtk_window_present(existing);
            return;
        }
    }
    auto panel = std::make_shared<plans::Panel>(channel);
    panel->build(parent);
    g_object_set_data(G_OBJECT(panel->window), key, GINT_TO_POINTER(1));
    channel->listen(panel->window, [weak = std::weak_ptr(panel)](JsonObject *reply) {
        if (auto self = weak.lock(); self && !self->closed && self->session.observe(reply))
            self->render();
    });
    using Weak = std::weak_ptr<plans::Panel>;
    g_timeout_add_full(
        G_PRIORITY_DEFAULT, 250,
        [](gpointer p) -> gboolean {
            auto self = static_cast<Weak *>(p)->lock();
            if (!self || self->closed)
                return G_SOURCE_REMOVE;
            if (self->session.tick())
                self->render();
            return G_SOURCE_CONTINUE;
        },
        new Weak(panel), [](gpointer p) { delete static_cast<Weak *>(p); });
    panel->attempt([&] { panel->session.refresh(); });
}
} // namespace temper
