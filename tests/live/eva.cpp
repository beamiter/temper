// Optional interoperability check against an explicitly supplied jcompaniond.
// tests/live/eva.sh creates both Unix endpoints in a fresh, offline profile.
#include "eva_conversation.hpp"
#include "eva_dialogue.hpp"
#include "eva_link.hpp"
#include "eva_plans.hpp"
#include <cassert>
#include <cstdio>
#include <map>
#include <stdexcept>
#include <string>
using namespace temper;
using namespace std;
namespace {
using Object = shared_ptr<JsonObject>;
string field(JsonObject *o, const char *key) {
    auto *n = json_object_get_member(o, key);
    return n && json_node_get_value_type(n) == G_TYPE_STRING ? json_node_get_string(n) : "";
}
struct Host {
    EvaLink link;
    EvaContext context{link.host_id(), "test-pane", "test-project", 1};
    shared_ptr<EvaChannel> channel =
        make_shared<EvaChannel>(context, [this](auto *o) { return link.send_workspace(o); });
    plans::Session plans{context, [this](auto *o) { return channel->send(o); }};
    eva_dialogue_detail::Dialogue dialogue{context, [this](auto *o) { return channel->send(o); }};
    eva_dialogue_detail::Conversation conversation{channel};
    map<string, Object> replies;
    Host() {
        link.enable_workspace([this](JsonObject *o) {
            auto type = field(o, "type");
            if (type == "operation_error" || type == "plan_result" || type == "memory_result")
                fprintf(stderr, "%s  %s %s\n", type.c_str(), field(o, "status").c_str(),
                        field(o, "reason").c_str());
            replies[type] = Object(json_object_ref(o), json_object_unref);
            eva_conversation_observe(channel, o);
            conversation.observe(o, dialogue.current_turn());
            dialogue.observe(o);
            plans.observe(o);
        });
    }
    void send(const char *type, const char *fields = "{}") {
        g_autoptr(JsonNode) root = json_from_string(fields, nullptr);
        auto *o = json_node_get_object(root);
        json_object_set_string_member(o, "type", type);
        json_object_set_object_member(o, "context", context.encode());
        assert(channel->send(json_object_ref(o)));
    }
};

void exercise() {
    Host a, b;
    auto wait = [&](const char *what, auto condition) {
        auto deadline = g_get_monotonic_time() + G_USEC_PER_SEC * 6;
        while (!condition()) {
            a.link.tick();
            b.link.tick();
            if (g_get_monotonic_time() > deadline) {
                fprintf(stderr, "Timeout waiting for %s. %s / %s. Plans %s / %s\n", what,
                        a.link.status().c_str(), b.link.status().c_str(), a.plans.status().c_str(),
                        b.plans.status().c_str());
                throw runtime_error(what);
            }
            g_usleep(10000);
        }
    };
    wait("host admission", [&] { return a.link.workspace_ready() && b.link.workspace_ready(); });
    a.send("context_observed");
    b.send("context_observed");
    wait("context binding", [&] { return a.replies.contains("goals") && b.replies.contains("goals"); });
    assert(a.context.matches(a.replies.at("goals").get()) && b.context.matches(b.replies.at("goals").get()));
    a.conversation.open();
    b.conversation.open();
    wait("initial pause", [&] { return a.conversation.ready() && b.conversation.ready(); });
    assert(a.conversation.paused() && b.conversation.paused());
    auto conversation_id = [](Host &h) {
        return field(h.replies.at("conversation_context").get(), "conversation_id");
    };
    auto original = conversation_id(a);
    assert(original != conversation_id(b));
    a.conversation.resume();
    wait("conversation resume", [&] { return a.conversation.ready() && !a.conversation.paused(); });
    assert(a.dialogue.start("Hello Eva"));
    wait("offline reply", [&] { return !a.dialogue.waiting(); });
    fprintf(stderr, "Dialogue %s\n", a.dialogue.status.c_str());
    assert(!a.dialogue.reply.empty());
    a.dialogue.displayed();

    // Move the working context, including its identity. The offline provider
    // does not promise any generated history suitable for replay.
    a.conversation.offer();
    wait("conversation export", [&] { return !a.conversation.busy(); });
    auto code = a.conversation.code();
    assert(eva_dialogue_detail::Conversation::valid_code(code));
    b.conversation.claim(code);
    wait("conversation move", [&] {
        return b.conversation.ready() && a.conversation.ready() && a.conversation.paused() &&
               b.conversation.paused() && conversation_id(b) == original && conversation_id(a) != original;
    });
    a.conversation.claim(code);
    wait("consumed transfer code", [&] { return a.conversation.ready(); });
    assert(field(a.replies.at("conversation_transfer").get(), "status") == "transfer_unavailable");
    b.conversation.offer();
    wait("second conversation export", [&] { return !b.conversation.code().empty(); });
    auto withdrawn = b.conversation.code();
    b.conversation.revoke();
    wait("conversation revocation", [&] { return b.conversation.ready(); });
    assert(field(b.replies.at("conversation_transfer").get(), "status") == "revoked");
    a.replies.erase("conversation_transfer");
    a.conversation.claim(withdrawn);
    wait("refused revoked code",
         [&] { return a.conversation.ready() && a.replies.contains("conversation_transfer"); });
    assert(field(a.replies.at("conversation_transfer").get(), "status") == "transfer_unavailable");
    b.conversation.reset();
    wait("clear working context", [&] { return b.conversation.ready() && conversation_id(b) != original; });
    a.conversation.close();
    b.conversation.close();

    a.send(
        "memory_propose",
        R"({"change":{"operation":"put","scope":{"kind":"project","id":"test-project"},"key":"sample","value":"offline fixture","expected_revision":null,"expires_at":null,"source_event_id":"test-event"}})");
    wait("memory review", [&] { return a.replies.contains("memory_review"); });
    auto *m = a.replies.at("memory_review").get();
    assert(a.context.matches(m));
    auto *review = json_object_get_object_member(m, "review");
    auto *change = json_object_get_object_member(review, "change");
    assert(field(change, "key") == "sample" && field(change, "value") == "offline fixture");
    auto *approval = json_object_new();
    json_object_set_string_member(approval, "type", "memory_approve");
    json_object_set_object_member(approval, "context", a.context.encode());
    json_object_set_int_member(approval, "review_id", json_object_get_int_member(review, "id"));
    json_object_set_string_member(approval, "digest", field(review, "digest").c_str());
    assert(a.channel->send(approval));
    wait("memory commit", [&] { return a.replies.contains("memory_result"); });
    assert(field(a.replies.at("memory_result").get(), "status") == "committed");
    b.send("memory_list",
           R"({"scope":{"kind":"project","id":"test-project"},"query":"sample","before_id":null})");
    wait("project memory", [&] { return b.replies.contains("memory_list"); });
    auto *list = b.replies.at("memory_list").get();
    assert(b.context.matches(list));
    auto *entries = json_object_get_array_member(list, "entries");
    assert(json_array_get_length(entries) == 1);
    assert(field(json_array_get_object_element(entries, 0), "value") == "offline fixture");

    a.plans.refresh();
    b.plans.refresh();
    wait("empty catalogs", [&] { return a.plans.loaded() && b.plans.loaded(); });
    assert(a.plans.catalog().empty() && b.plans.catalog().empty());
    a.plans.create({{"read", "research", "Read sample", {}}, {"check", "testing", "Check sample", {"read"}}});
    wait("saved plan", [&] { return !a.plans.busy() && a.plans.catalog().size() == 1; });
    auto id = a.plans.catalog()[0].id;
    a.plans.review(id);
    wait("reviewed plan", [&] { return !a.plans.busy() && a.plans.reviewed() == id; });
    a.plans.offer(b.plans.address());
    wait("transfer offer", [&] { return !a.plans.busy() && !a.plans.code().empty(); });
    b.plans.claim(a.plans.code());
    wait("transfer claim", [&] { return !b.plans.busy() && b.plans.catalog().size() == 1; });
    assert(b.plans.catalog()[0].id == id);
    a.plans.refresh();
    wait("original host released", [&] { return a.plans.loaded() && a.plans.catalog().empty(); });
    // A watch binds only an opaque ID and two explicit status observations.
    // Neither a command string nor any output appears on this path.
    a.context.task_id = "shell-test";
    ++a.context.revision;
    a.channel->invalidate();
    a.channel = make_shared<EvaChannel>(a.context, [&](JsonObject *o) { return a.link.send_workspace(o); });
    a.send("context_observed");
    auto observe = [&](const char *status, int revision) {
        auto *msg = json_object_new();
        json_object_set_string_member(msg, "type", "task_observation");
        json_object_set_string_member(msg, "task_id", a.context.task_id.c_str());
        json_object_set_int_member(msg, "context_revision", revision);
        json_object_set_string_member(msg, "status", status);
        assert(a.channel->send(msg));
    };
    observe("running", 1);
    a.send("watch_task");
    wait("watch receipt", [&] { return a.replies.contains("cognition_proposal_result"); });
    assert(field(a.replies.at("cognition_proposal_result").get(), "status") == "goal_active");
    auto goals = [&](unsigned count) {
        auto *result = a.replies.at("goals").get();
        return a.context.matches(result) &&
               json_array_get_length(json_object_get_array_member(result, "goals")) == count;
    };
    a.send("goal_list");
    wait("active watch", [&] { return goals(1); });
    observe("succeeded", 2);
    a.send("goal_list");
    wait("completed watch", [&] { return goals(0); });
    a.link.withdraw();
    b.link.withdraw();
    wait("withdrawals", [&] { return a.link.cleared_to_close() && b.link.cleared_to_close(); });
    puts("jcompaniond offline dialogue, conversation move and revocation, shared project memory, two-host "
         "plan transfer, goal watch and "
         "withdrawal passed");
}
} // namespace
int main(int argc, char **argv) {
    if (argc != 2 || string(argv[1]) != "--isolated-test" ||
        g_strcmp0(g_getenv("XDG_SESSION_ID"), "temper-fixture"))
        return 2;
    exercise();
}
