#include "eva_plan_proofs.hpp"
#include <cassert>
#include <limits>
#include <stdexcept>

using namespace std;
using namespace temper::plans;
namespace {
const string snapshot(64, 'a'), digest(64, 'b');
constexpr auto failures = "repair_failures", checks = "prepared_goal_checks";
JsonObject *parse(const char *json) {
    g_autoptr(JsonNode) root = json_from_string(json, nullptr);
    assert(root);
    return json_node_dup_object(root);
}
void put(JsonObject *o, const char *key, const string &value) {
    json_object_set_string_member(o, key, value.c_str());
}
JsonObject *row(JsonObject *o, const char *key, unsigned i = 0) {
    return json_array_get_object_element(json_object_get_array_member(o, key), i);
}
// The surrounding Session independently verifies context, plan identity,
// graph order and origin. Supply only the proof fields consumed here.
JsonObject *page(int offset, int total) {
    auto *o = parse(
        R"({"type":"plan_repair_proof_page","nodes":[],"repair_failures":[],"prepared_goal_checks":[],"next_offset":null})");
    json_object_set_int_member(o, "offset", offset);
    put(o, "repair_snapshot", snapshot);
    if (offset + 8 < total)
        json_object_set_int_member(o, "next_offset", offset + 8);
    for (int i = offset; i < total && i < offset + 8; ++i) {
        auto add = [&](const char *key, const char *json) {
            auto *entry = parse(json);
            put(entry, "node_id", "验证 " + to_string(i));
            put(entry, "operation_id", "op-" + to_string(i));
            json_array_add_object_element(json_object_get_array_member(o, key), entry);
            return entry;
        };
        add("nodes", R"({"state":"failed","proof":{"task_id":"task","receipt":{"verified":false}}})");
        auto *failure = add(failures, R"({"validation_attempt":2,"exit_code":1})");
        put(failure, "repair_digest", digest);
        add(checks, R"({"verdict":"matched"})");
    }
    return o;
}
void empty(JsonObject *o, const char *key) {
    json_object_set_array_member(o, key, json_array_new());
}
void rejects(ProofReview &review, JsonObject *o) {
    auto old = review.snapshot;
    auto count = review.failures.size(), goals = review.goals.size();
    try {
        review.accept(o);
        assert(false);
    } catch (const invalid_argument &) {
        assert(old == review.snapshot && count == review.failures.size() && goals == review.goals.size());
    }
}
void invalid(auto mutate) {
    ProofReview review;
    g_autoptr(JsonObject) o = page(0, 2);
    mutate(o);
    rejects(review, o);
}
void paging() {
    ProofReview review;
    rejects(review, nullptr);
    for (int offset = 0; offset < 32; offset += 8) {
        g_autoptr(JsonObject) o = page(offset, 32);
        if (offset == 24) {
            json_object_set_int_member(o, "next_offset", 32);
            rejects(review, o);
            json_object_set_null_member(o, "next_offset");
        }
        review.accept(o);
        rejects(review, o);
    }
    assert(review.failures.size() == 32 && review.goals.size() == 32 && review.snapshot == snapshot);
    const auto &last = review.failures.back();
    assert(last.node == "验证 31" && last.attempt == 2 && last.exit_code == 1 && last.digest == digest);
    assert(review.goals.at(last.node) == "matched");

    review = {};
    g_autoptr(JsonObject) first = page(0, 9);
    g_autoptr(JsonObject) final = page(8, 9);
    rejects(review, final);
    review.accept(first);
    put(final, "repair_snapshot", digest);
    rejects(review, final);
    put(final, "repair_snapshot", snapshot);
    for (auto key : {failures, checks}) {
        // The node and row agree locally but reuse an earlier page's identity.
        for (auto id : {"node_id", "operation_id"}) {
            g_autoptr(JsonObject) clash = page(8, 9);
            empty(clash, key == failures ? checks : failures);
            for (auto *item : {row(clash, "nodes"), row(clash, key)})
                put(item, id, json_object_get_string_member(row(first, key), id));
            rejects(review, clash);
        }
    }
    review.accept(final);
    assert(review.failures.size() == 9 && review.goals.size() == 9);
}
void bounds() {
    g_autoptr(JsonObject) o = page(0, 2);
    empty(o, checks);
    empty(o, failures);
    ProofReview review;
    review.accept(o);
    assert(review.snapshot == snapshot && review.failures.empty() && review.goals.empty());
    g_autoptr(JsonObject) edge = page(0, 2);
    for (unsigned i : {0u, 1u}) {
        put(row(edge, "nodes", i), "state", i ? "unknown" : "in_flight");
        json_object_set_int_member(row(edge, failures, i), "exit_code", i ? INT32_MIN : INT32_MAX);
        json_object_set_int_member(row(edge, failures, i), "validation_attempt", INT64_MAX);
    }
    review = {};
    review.accept(edge);
    assert(review.failures.back().exit_code == INT32_MIN && review.failures.front().attempt == INT64_MAX);
    empty(edge, failures);
    put(row(edge, checks), "verdict", "awaiting");
    put(row(edge, checks, 1), "verdict", "mismatch");
    json_object_set_null_member(json_object_get_object_member(row(edge, "nodes"), "proof"), "task_id");
    review = {};
    review.accept(edge);
    assert(review.goals.at("验证 0") == "awaiting" && review.goals.at("验证 1") == "mismatch");
}
} // namespace

int main() {
    paging();
    bounds();
    invalid([](auto *o) { put(o, "type", "plan_proof_page"); });
    invalid([](auto *o) { empty(o, "nodes"); });
    invalid([](auto *o) { json_object_set_int_member(o, "next_offset", 8); });
    invalid([](auto *o) { put(o, "repair_snapshot", string(64, 'A')); });
    invalid([](auto *o) { put(row(o, failures), "repair_digest", string(63, '0')); });
    invalid([](auto *o) { put(row(o, failures), "extra", "unknown"); });
    invalid([](auto *o) { put(row(o, failures), "exit_code", "2"); });
    invalid([](auto *o) { json_object_set_double_member(row(o, failures), "validation_attempt", 1.0); });
    for (auto n : {0, -1})
        invalid([=](auto *o) { json_object_set_int_member(row(o, failures), "validation_attempt", n); });
    for (int64_t code : {int64_t(0), int64_t(INT32_MAX) + 1, int64_t(INT32_MIN) - 1})
        invalid([=](auto *o) { json_object_set_int_member(row(o, failures), "exit_code", code); });
    for (auto key : {checks, failures}) {
        invalid([=](auto *o) { json_object_remove_member(o, key); });
        invalid([=](auto *o) { json_object_set_null_member(o, key); });
        invalid([=](auto *o) { put(row(o, key), "operation_id", "op-1"); });
        invalid([=](auto *o) { put(row(o, key), "node_id", "foreign"); });
        invalid([=](auto *o) { json_array_add_null_element(json_object_get_array_member(o, key)); });
        invalid([=](auto *o) {
            for (auto id : {"node_id", "operation_id"})
                put(row(o, key, 1), id, json_object_get_string_member(row(o, key), id));
        });
    }
    invalid([](auto *o) { put(row(o, "nodes"), "state", "cancelled"); });
    invalid([](auto *o) {
        json_object_set_null_member(json_object_get_object_member(row(o, "nodes"), "proof"), "task_id");
    });
    invalid([](auto *o) {
        empty(o, failures);
        json_object_set_null_member(row(o, "nodes"), "proof");
    });
    invalid([](auto *o) { put(row(o, checks, 1), "verdict", "unknown"); });
    invalid([](auto *o) {
        empty(o, failures);
        put(row(o, "nodes"), "state", "completed");
        put(row(o, checks), "verdict", "mismatch");
    });
    invalid([](auto *o) {
        empty(o, failures);
        auto *proof = json_object_get_object_member(row(o, "nodes"), "proof");
        json_object_set_boolean_member(json_object_get_object_member(proof, "receipt"), "verified", true);
        put(row(o, checks), "verdict", "awaiting");
    });
}
