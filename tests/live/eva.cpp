// Optional interoperability check against an explicitly supplied jcompaniond.
// tests/live/eva.sh creates both Unix endpoints in a fresh, offline profile.
#include "eva_conversation.hpp"
#include "eva_dialogue.hpp"
#include "eva_link.hpp"
#include "eva_materials.hpp"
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
    EvaContext context;
    shared_ptr<EvaChannel> channel = make_shared<EvaChannel>(
        context, [this](auto *o) { return link.send_workspace(o); }, true, true, true);
    plans::Session plans{channel};
    eva_dialogue_detail::Dialogue dialogue{context, [this](auto *o) { return channel->send(o); }};
    eva_dialogue_detail::Conversation conversation{channel};
    materials::Upload upload{channel};
    map<string, Object> replies;
    explicit Host(bool fixture = false)
        : context{link.host_id(), "test-pane",
                  fixture ? "mission:00000000-0000-4000-8000-000000000001" : "test-project", 1,
                  fixture ? "build" : ""} {
        link.enable_workspace([this](JsonObject *o) {
            auto type = field(o, "type");
            if (type == "operation_error" || type == "plan_result" || type == "memory_result")
                fprintf(stderr, "%s  %s %s\n", type.c_str(), field(o, "status").c_str(),
                        field(o, "reason").c_str());
            replies[type] = Object(json_object_ref(o), json_object_unref);
            eva_inbox_observe(channel, o);
            eva_conversation_observe(channel, o);
            conversation.observe(o, dialogue.current_turn());
            upload.observe(o);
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

void binding() {
    Host h(true);
    auto wait = [&](const char *what, auto ready) {
        auto end = g_get_monotonic_time() + 6 * G_USEC_PER_SEC;
        while (!ready()) {
            h.link.tick();
            if (g_get_monotonic_time() > end)
                throw runtime_error(string(what) + " · " + h.plans.status());
            g_usleep(10000);
        }
    };
    wait("admission", [&] { return h.link.plan_actions_supported(); });
    h.send("context_observed");
    wait("context", [&] { return h.replies.contains("goals"); });
    auto *status = json_object_new();
    json_object_set_string_member(status, "type", "task_observation");
    json_object_set_string_member(status, "task_id", "build");
    json_object_set_int_member(status, "context_revision", 3);
    json_object_set_string_member(status, "status", "failed");
    assert(h.channel->send(status));
    h.send("dialogue_start",
           R"({"turn_id":"plan-turn","text":"Where did the build fail?","approved_selection":null})");
    wait("offline task suggestion", [&] { return eva_suggestions(h.channel).size() == 1; });
    auto item = eva_suggestions(h.channel).front();
    auto idle = [&] { return !h.plans.busy(); };
    h.plans.refresh();
    wait("catalog", idle);
    plans::Graph graph;
    for (int i = 0; i < 8; ++i)
        graph.push_back({"after-" + to_string(i), "review", "Review the result", {"verify"}});
    graph.push_back({"verify", "testing", "Inspect the offline build", {}});
    h.plans.create(graph);
    wait("create", idle);
    assert(h.plans.catalog().size() == 1);
    auto plan = h.plans.catalog().front().id;
    auto review = [&] {
        if (!h.plans.loaded()) {
            h.plans.refresh();
            wait("refresh", idle);
        }
        h.plans.review(plan);
        wait("review", idle);
        assert(h.plans.reviewed() == plan);
    };
    review();
    assert(h.plans.ready_nodes() == vector<string>{"verify"});
    h.plans.bind_suggestion("verify", item);
    wait("bind", idle);
    assert(h.plans.draft().suggestion == item && !h.replies.contains("agent_handoff"));
    h.plans.approve(h.plans.draft().selection);
    assert(eva_suggestions(h.channel).empty());
    wait("handoff", idle);
    assert(field(h.replies.at("plan_approval_result").get(), "status") == "handoff_sent");
    auto *job = json_object_get_object_member(h.replies.at("agent_handoff").get(), "handoff");
    assert(h.context.matches(job) && field(job, "title") == item->title);
    assert(field(job, "goal") ==
           "Plan role: testing\nPlan task: Inspect the offline build\n\nReviewed proposal:\n" + item->goal);
    for (auto outcome : {"composer_opened", "composer_closed"}) {
        auto *body = json_object_new(), *result = json_object_new();
        json_object_set_string_member(body, "type", "agent_handoff_receipt");
        json_object_set_string_member(body, "operation_id", field(job, "operation_id").c_str());
        json_object_set_object_member(body, "outcome", result);
        json_object_set_string_member(result, "outcome", outcome);
        assert(h.channel->send(body));
        review();
        assert(h.plans.detail().find(string(outcome) == "composer_opened"
                                         ? "in_flight  ·  verify"
                                         : "cancelled  ·  verify") != string::npos);
    }
    h.link.withdraw();
    wait("withdrawal", [&] { return h.link.cleared_to_close(); });
    puts("Offline suggestion binding, two-page review, handoff and cancellation passed");
}

void exercise() {
    Host a;
    auto other = make_unique<Host>();
    auto &b = *other;
    auto wait = [&](const char *what, auto condition) {
        auto deadline = g_get_monotonic_time() + G_USEC_PER_SEC * 6;
        while (!condition()) {
            a.link.tick();
            if (other)
                other->link.tick();
            if (g_get_monotonic_time() > deadline) {
                fprintf(stderr, "Timeout waiting for %s. %s / %s. Plans %s / %s\n", what,
                        a.link.status().c_str(), other ? other->link.status().c_str() : "offline",
                        a.plans.status().c_str(), other ? other->plans.status().c_str() : "offline");
                throw runtime_error(what);
            }
            g_usleep(10000);
        }
    };
    wait("host admission", [&] { return a.link.workspace_ready() && b.link.workspace_ready(); });
    assert(a.link.extended_workspace() && b.link.extended_workspace());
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
    materials::Packet packet;
    packet.project = a.context.project_id;
    packet.conversation = "temper-local-materials";
    packet.notes[0] = "Review a local excerpt";
    string excerpt;
    for (int i = 0; i < 3200; ++i)
        excerpt += "中文\n";
    packet.items.push_back({"FileExcerpt", "sample.cpp", excerpt});
    packet.items.push_back({"Diff", "Captured task diff", "-before\n+after\n"});
    packet.items.push_back({"Log", "Validation log", "Test started\nPartial capture.\n", true});
    assert(a.upload.begin(packet));
    wait("workspace review", [&] { return a.upload.ready() || !a.upload.busy(); });
    assert(a.upload.ready());
    a.replies.erase("ack");
    a.upload.cancel();
    wait("workspace cancellation", [&] { return a.replies.contains("ack"); });
    assert(!a.dialogue.start("Stale attempt", &a.upload));
    assert(a.upload.begin(packet));
    wait("renewed workspace review", [&] { return a.upload.ready(); });
    assert(a.dialogue.start("Summarize this example", &a.upload));
    wait("one-use workspace dialogue", [&] { return !a.dialogue.waiting(); });
    assert(!a.upload.busy() && !a.dialogue.reply.empty());
    a.dialogue.displayed();
    assert(!a.dialogue.start("Stale attempt", &a.upload));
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
    assert(!a.conversation.history_available());
    assert(b.conversation.history_available() && !b.replies.contains("dialogue_history"));
    assert(b.conversation.load_history());
    wait("moved history", [&] { return !b.conversation.history_loading(); });
    assert(field(b.replies.at("dialogue_history").get(), "status") == "ok");
    fprintf(stderr, "History %s\n", b.conversation.history_status().c_str());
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
    assert(!b.conversation.history_available() && b.conversation.history_text().empty());
    a.conversation.close();
    b.conversation.close();

    a.send(
        "memory_propose_typed",
        R"({"kind":"procedure","change":{"operation":"put","scope":{"kind":"project","id":"test-project"},"key":"sample","value":"offline fixture","expected_revision":null,"expires_at":null,"source_event_id":"test-event"}})");
    wait("memory review", [&] { return a.replies.contains("memory_typed_review"); });
    auto *m = a.replies.at("memory_typed_review").get();
    assert(a.context.matches(m) && field(m, "kind") == "procedure");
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
    constexpr auto list_sample =
        R"({"scope":{"kind":"project","id":"test-project"},"query":"sample","before_id":null})";
    b.send("memory_list", list_sample);
    wait("project memory", [&] { return b.replies.contains("memory_list_with_metadata"); });
    auto *list = b.replies.at("memory_list_with_metadata").get();
    assert(b.context.matches(list));
    auto *entries = json_object_get_array_member(list, "entries");
    assert(json_array_get_length(entries) == 1);
    auto *item = json_array_get_object_element(entries, 0);
    auto *entry = json_object_get_object_member(item, "entry");
    auto *metadata = json_object_get_object_member(item, "metadata");
    assert(field(entry, "value") == "offline fixture");
    assert(field(metadata, "kind") == "procedure" && field(metadata, "origin") == "user");
    assert(!json_object_has_member(metadata, "confidence"));

    // Scope discovery lists persisted names without a context or a model grant.
    auto *discover = json_object_new();
    json_object_set_string_member(discover, "type", "memory_scopes");
    json_object_set_null_member(discover, "after");
    assert(b.channel->send(discover));
    wait("persisted memory scopes", [&] { return b.replies.contains("memory_scopes"); });
    auto *scopes = json_object_get_array_member(b.replies.at("memory_scopes").get(), "scopes");
    bool found = false;
    for (unsigned i = 0; i < json_array_get_length(scopes); ++i) {
        auto *scope = json_array_get_object_element(scopes, i);
        if (field(scope, "kind") == "project" && field(scope, "id") == b.context.project_id)
            found = true;
    }
    assert(found);

    // The second host must see the exact revision it assessed before it can
    // approve or cancel. Review alone must not change the stored procedure.
    g_autoptr(JsonObject) assessment = json_object_new();
    json_object_set_string_member(assessment, "operation", "set_confidence");
    json_object_set_int_member(assessment, "id", json_object_get_int_member(entry, "id"));
    json_object_set_int_member(assessment, "expected_revision",
                               json_object_get_int_member(entry, "revision"));
    json_object_set_int_member(assessment, "confidence_permille", 750);
    json_object_set_int_member(assessment, "half_life_ms", 86400000);
    auto *propose = json_object_new();
    json_object_set_string_member(propose, "type", "memory_propose");
    json_object_set_object_member(propose, "context", b.context.encode());
    json_object_set_object_member(propose, "change", json_object_ref(assessment));
    assert(b.channel->send(propose));
    wait("confidence review", [&] { return b.replies.contains("memory_review"); });
    auto *response = b.replies.at("memory_review").get();
    assert(b.context.matches(response));
    auto *confidence = json_object_get_object_member(response, "review");
    auto review_id = json_object_get_int_member(confidence, "id");
    assert(review_id > 0 && field(confidence, "digest").size() == 64);
    assert(json_object_equal(assessment, json_object_get_object_member(confidence, "change")));
    assert(json_object_equal(entry, json_object_get_object_member(confidence, "target")));
    auto *cancel = json_object_new();
    json_object_set_string_member(cancel, "type", "memory_cancel");
    json_object_set_int_member(cancel, "review_id", review_id);
    b.replies.erase("memory_result");
    assert(b.channel->send(cancel));
    wait("confidence cancellation", [&] { return b.replies.contains("memory_result"); });
    auto *result = b.replies.at("memory_result").get();
    assert(field(result, "status") == "cancelled" &&
           json_object_get_int_member(result, "review_id") == review_id);
    a.send("memory_list", list_sample);
    wait("unchanged memory after cancellation",
         [&] { return a.replies.contains("memory_list_with_metadata"); });
    auto *again = a.replies.at("memory_list_with_metadata").get();
    assert(a.context.matches(again));
    auto *unchanged = json_object_get_array_member(again, "entries");
    assert(json_array_get_length(unchanged) == 1 &&
           json_object_equal(item, json_array_get_object_element(unchanged, 0)));

    a.plans.refresh();
    b.plans.refresh();
    wait("empty catalogs", [&] { return a.plans.loaded() && b.plans.loaded(); });
    assert(a.plans.catalog().empty() && b.plans.catalog().empty());
    a.plans.create({{"read", "research", "Read sample", {}}, {"check", "testing", "Check sample", {"read"}}});
    wait("saved plan", [&] { return !a.plans.busy() && a.plans.catalog().size() == 1; });
    auto id = a.plans.catalog()[0].id;
    a.plans.review(id);
    wait("reviewed plan", [&] { return !a.plans.busy() && a.plans.reviewed() == id; });
    assert(a.link.plan_actions_supported() && b.link.plan_actions_supported());
    assert(a.plans.ready_nodes() == vector<string>{"read"});
    a.plans.prepare("read");
    wait("read-only plan draft", [&] { return !a.plans.busy(); });
    assert(a.plans.draft().title == "Read sample" &&
           a.plans.draft().goal == "Plan role: research\nPlan task: Read sample");
    assert(!a.replies.contains("agent_handoff"));
    a.plans.forget_draft();
    a.plans.offer(b.plans.address());
    wait("transfer offer", [&] { return !a.plans.busy() && !a.plans.code().empty(); });
    b.plans.claim(a.plans.code());
    wait("transfer claim", [&] { return !b.plans.busy() && b.plans.catalog().size() == 1; });
    assert(b.plans.catalog()[0].id == id);
    a.plans.refresh();
    wait("original host released", [&] { return a.plans.loaded() && a.plans.catalog().empty(); });
    // A recovery code can outlive the original host. It cannot take control
    // from a live owner, and a cancelled or consumed code has no authority.
    auto issue = [&] {
        b.plans.review(id);
        wait("review after transfer", [&] { return !b.plans.busy() && b.plans.reviewed() == id; });
        b.plans.export_recovery();
        wait("recovery code", [&] { return !b.plans.busy(); });
        assert(b.plans.recovery_code().size() == 32);
        return b.plans.recovery_code();
    };
    const auto cancelled = issue();
    b.plans.cancel_recovery();
    wait("cancel recovery", [&] { return !b.plans.busy(); });
    assert(b.plans.recovery_code().empty());
    assert(field(b.replies.at("plan_recovery_result").get(), "status") == "plan_recovery_cancelled");
    const auto recovery_code = issue();
    assert(cancelled != recovery_code);
    auto recover = [&](const string &token, const char *expected) {
        a.plans.refresh();
        wait("recovery catalog", [&] { return !a.plans.busy() && a.plans.loaded(); });
        a.replies.erase("plan_recovery_result");
        a.plans.claim_recovery(token);
        wait("recovery result",
             [&] { return !a.plans.busy() && a.replies.contains("plan_recovery_result"); });
        assert(field(a.replies.at("plan_recovery_result").get(), "status") == expected);
    };
    recover(recovery_code, "plan_recovery_owner_connected");
    b.link.withdraw();
    wait("owner withdrawal", [&] { return b.link.cleared_to_close(); });
    other.reset();
    recover(cancelled, "plan_recovery_unavailable");
    recover(recovery_code, "plan_recovered");
    assert(a.plans.loaded() && a.plans.catalog().size() == 1 && a.plans.catalog().front().id == id);
    recover(recovery_code, "plan_recovery_unavailable");
    // Retire a never-started plan in this isolated profile. Retirement
    // must not execute a task or grant access to an archived report.
    a.plans.review(id);
    wait("review before retirement", [&] { return !a.plans.busy(); });
    assert(a.plans.can_retire() && !a.plans.can_seal());
    a.plans.retire();
    wait("retired plan removed from catalog", [&] { return !a.plans.busy(); });
    assert(a.plans.loaded() && a.plans.catalog().empty());
    assert(field(a.replies.at("plan_result").get(), "status") == "plan_retired");
    if (a.link.reports_supported()) {
        a.send("plan_report_catalog", R"({"offset":0,"catalog_digest":null})");
        wait("empty saved reports", [&] { return a.replies.contains("plan_report_catalog_page"); });
        auto *page = a.replies.at("plan_report_catalog_page").get();
        assert(a.context.matches(page));
        assert(json_array_get_length(json_object_get_array_member(page, "reports")) == 0);
        puts("Reviewed retirement and empty retained report catalog passed");
    }
    // Explicitly approve one harmless test draft, then close its composer.
    // No task, command, validation receipt or model call is created.
    a.plans.create({{"review", "review", "Review an offline fixture", {}}});
    wait("handoff test catalog", [&] { return !a.plans.busy() && a.plans.catalog().size() == 1; });
    a.plans.review(a.plans.catalog()[0].id);
    wait("handoff review", [&] { return !a.plans.busy(); });
    a.plans.prepare("review");
    wait("handoff draft", [&] { return !a.plans.busy(); });
    auto draft = a.plans.draft();
    assert(draft.node == "review" && !draft.selection.empty());
    a.plans.approve(draft.selection);
    wait("handoff sent", [&] { return !a.plans.busy() && a.replies.contains("agent_handoff"); });
    assert(field(a.replies.at("plan_approval_result").get(), "status") == "handoff_sent");
    auto *handoff = json_object_get_object_member(a.replies.at("agent_handoff").get(), "handoff");
    assert(a.context.matches(handoff) && field(handoff, "title") == draft.title &&
           field(handoff, "goal") == draft.goal);
    auto *receipt = json_object_new(), *outcome = json_object_new();
    json_object_set_string_member(receipt, "type", "agent_handoff_receipt");
    json_object_set_string_member(receipt, "operation_id", field(handoff, "operation_id").c_str());
    json_object_set_object_member(receipt, "outcome", outcome);
    json_object_set_string_member(outcome, "outcome", "composer_closed");
    assert(a.channel->send(receipt));
    puts("Scoped node preparation, dismissal and explicitly approved handoff passed");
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
    wait("withdrawal", [&] { return a.link.cleared_to_close(); });
    puts("jcompaniond offline dialogue, one-use workspace materials, conversation transfer, history and "
         "revocation, typed project memory, scope discovery, confidence review and cancellation, "
         "two-host plan transfer, offline plan recovery, goal watch and withdrawal passed");
}
} // namespace
int main(int argc, char **argv) {
    if (argc != 2 || g_strcmp0(g_getenv("XDG_SESSION_ID"), "temper-fixture"))
        return 2;
    if (string(argv[1]) == "--isolated-suggestion")
        binding();
    else if (string(argv[1]) == "--isolated-test")
        exercise();
    else
        return 2;
}
