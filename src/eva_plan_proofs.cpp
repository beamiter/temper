#include "eva_plan_proofs.hpp"
#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

namespace temper::plans {
using namespace std;
namespace {
void require(bool ok) {
    if (!ok)
        throw invalid_argument("Invalid or stale verification evidence. Review the plan again.");
}
JsonObject *object(JsonNode *n) {
    require(n && JSON_NODE_HOLDS_OBJECT(n));
    return json_node_get_object(n);
}
string field(JsonObject *o, const char *key) {
    auto *v = json_object_get_member(o, key);
    require(v && json_node_get_value_type(v) == G_TYPE_STRING);
    return json_node_get_string(v);
}
int64_t number(JsonObject *o, const char *key) {
    auto *v = json_object_get_member(o, key);
    require(v && json_node_get_value_type(v) == G_TYPE_INT64);
    return json_node_get_int(v);
}
string digest(JsonObject *o, const char *key) {
    auto value = field(o, key);
    require(value.size() == 64 && value.find_first_not_of("0123456789abcdef") == string::npos);
    return value;
}
bool identifier(const string &s) {
    return !s.empty() && s.size() <= 128 && ranges::all_of(s, [](unsigned char c) {
        return g_ascii_isalnum(c) || c == '_' || c == '-' || c == '.' || c == ':';
    });
}
vector<JsonObject *> rows(JsonObject *o, const char *key, size_t limit) {
    auto *n = json_object_get_member(o, key);
    require(n && JSON_NODE_HOLDS_ARRAY(n));
    auto *a = json_node_get_array(n);
    auto length = json_array_get_length(a);
    require(length <= limit);
    vector<JsonObject *> result;
    for (guint i = 0; i < length; ++i)
        result.push_back(object(json_array_get_element(a, i)));
    return result;
}
bool verified(JsonObject *proof) {
    auto *receipt = json_object_get_member(proof, "receipt");
    if (!receipt || JSON_NODE_HOLDS_NULL(receipt))
        return false;
    auto *v = json_object_get_member(object(receipt), "verified");
    require(v && json_node_get_value_type(v) == G_TYPE_BOOLEAN);
    return json_node_get_boolean(v);
}
} // namespace

void ProofReview::accept(JsonObject *page) {
    // A rejected last row must not publish earlier rows from the same page.
    auto next = *this;
    next.append(page);
    *this = move(next);
}

void ProofReview::append(JsonObject *page) {
    require(page && field(page, "type") == "plan_repair_proof_page" && next_offset >= 0 &&
            number(page, "offset") == next_offset);
    auto current = digest(page, "repair_snapshot");
    require(snapshot.empty() || current == snapshot);
    snapshot = move(current);
    const auto nodes = rows(page, "nodes", 8);
    require(!nodes.empty());
    auto *next = json_object_get_member(page, "next_offset");
    if (next && !JSON_NODE_HOLDS_NULL(next)) {
        require(nodes.size() == 8 && next_offset < 24 && number(page, "next_offset") == next_offset + 8);
        next_offset += 8;
    } else
        next_offset = -1;

    // Each collection is unique across pages. A single node can legitimately
    // have both a matched goal and a failed verification.
    auto match = [&](const string &id, const string &op) {
        require(!id.empty() && id.size() <= 192 && g_utf8_validate(id.data(), id.size(), nullptr) &&
                identifier(op));
        for (auto *p = id.c_str(); *p; p = g_utf8_next_char(p))
            require(!g_unichar_iscntrl(g_utf8_get_char(p)));
        auto it = ranges::find_if(nodes, [&](auto *node) { return field(node, "node_id") == id; });
        require(it != nodes.end() && field(*it, "operation_id") == op);
        return *it;
    };
    for (auto *entry : rows(page, "repair_failures", nodes.size())) {
        require(json_object_get_size(entry) == 5);
        auto id = field(entry, "node_id"), op = field(entry, "operation_id");
        auto *node = match(id, op);
        auto state = field(node, "state");
        require((state == "failed" || state == "unknown" || state == "in_flight") &&
                identifier(field(object(json_object_get_member(node, "proof")), "task_id")));
        auto attempt = number(entry, "validation_attempt"), code = number(entry, "exit_code");
        require(attempt > 0 && code != 0 && code >= numeric_limits<int32_t>::min() &&
                code <= numeric_limits<int32_t>::max());
        require(failure_operations.insert(op).second &&
                ranges::find(failures, id, &Failure::node) == failures.end());
        failures.push_back({id, digest(entry, "repair_digest"), attempt, code});
    }
    for (auto *entry : rows(page, "prepared_goal_checks", nodes.size())) {
        require(json_object_get_size(entry) == 3);
        auto id = field(entry, "node_id"), op = field(entry, "operation_id"),
             verdict = field(entry, "verdict");
        auto *node = match(id, op);
        auto *proof = object(json_object_get_member(node, "proof"));
        require(verdict == "matched" || ((verdict == "awaiting" || verdict == "mismatch") &&
                                         field(node, "state") != "completed" && !verified(proof)));
        require(goal_operations.insert(op).second && goals.emplace(id, verdict).second);
    }
}
} // namespace temper::plans
