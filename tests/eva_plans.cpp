#include "eva_plans.hpp"
#include <cassert>
#include <stdexcept>
#include <string_view>

using namespace std;
using namespace temper;
using namespace temper::plans;

namespace {
const EvaContext source{"desktop", "pane-A", "project", 7};
const EvaContext receiver{"desktop-2", "pane-B", "project", 4};
const Graph graph{{"inspect", "research", "Inspect a local file", {}},
                  {"verify", "testing", "Verify the result", {"inspect"}}};
const string digest(64, 'a'), ticket(32, 'b');

template <typename F> void rejects(F f) {
    try {
        f();
        assert(false);
    } catch (const invalid_argument &) {
    }
}
string text(JsonObject *o, const char *key) {
    return json_object_get_string_member(o, key);
}
JsonObject *packet(const char *type, const string &payload = "{}", const EvaContext &scope = source) {
    g_autoptr(JsonNode) root = json_from_string(payload.c_str(), nullptr);
    assert(root);
    auto *o = json_node_dup_object(root);
    json_object_set_string_member(o, "type", type);
    if (string(type) != "plan_result")
        json_object_set_object_member(o, "context", scope.encode());
    return o;
}

JsonObject *catalog() {
    auto *o = packet(
        "plan_catalog",
        R"({"plans":[{"plan_id":"p","label":"Inspect","node_count":2,"state":"unstarted","counts":{"ready":1,"blocked":1,"in_flight":0,"completed":0,"failed":0,"cancelled":0,"unknown":0},"retirable":false}]})");
    auto *entry = json_array_get_object_element(json_object_get_array_member(o, "plans"), 0);
    json_object_set_object_member(entry, "origin", source.encode());
    return o;
}
JsonObject *view() {
    auto *o = packet(
        "plan_view",
        R"({"plan_id":"p","nodes":[{"node_id":"inspect","operation_id":null,"state":"ready"},{"node_id":"verify","operation_id":null,"state":"blocked"}]})");
    json_object_set_string_member(o, "plan_json", encode(graph).c_str());
    json_object_set_string_member(o, "evidence_digest", digest.c_str());
    return o;
}
JsonObject *page(unsigned offset) {
    auto *o = packet(
        "plan_proof_page",
        offset == 0
            ? R"({"plan_id":"p","offset":0,"next_offset":1,"nodes":[{"node_id":"inspect","operation_id":null,"state":"ready"}]})"
            : R"({"plan_id":"p","offset":1,"next_offset":null,"nodes":[{"node_id":"verify","operation_id":null,"state":"blocked"}]})");
    json_object_set_string_member(o, "digest", digest.c_str());
    return o;
}
JsonObject *offer(int ms) {
    auto *o = packet("plan_transfer_offer", R"({"plan_id":"p","status":"plan_transfer_offered"})");
    json_object_set_string_member(o, "code", ticket.c_str());
    json_object_set_int_member(o, "expires_in_ms", ms);
    json_object_set_object_member(o, "receiver", receiver.encode());
    return o;
}

void protocol() {
    vector<string> sent;
    Session other(receiver, [](JsonObject *o) {
        json_object_unref(o);
        return false;
    });
    Session plans(source, [&](JsonObject *body) {
        assert(source.matches(body));
        auto type = text(body, "type");
        if (type == "plan_create")
            assert(decode(text(body, "plan_json")) == graph);
        else if (type == "plan_proof_read")
            assert(text(body, "digest") == digest && text(body, "plan_id") == "p");
        else if (type == "plan_transfer_export") {
            assert(text(body, "evidence_digest") == digest && text(body, "plan_id") == "p");
            auto *to = json_object_get_object_member(body, "receiver");
            assert(text(to, "pane_id") == receiver.pane_id && text(to, "project_id") == source.project_id);
        } else if (type == "plan_transfer_claim")
            assert(text(body, "code") == ticket);
        else
            assert(type == "plan_catalog" || type == "plan_review");
        sent.push_back(type);
        json_object_unref(body);
        return true;
    });
    auto receive = [&](JsonObject *msg) {
        g_autoptr(JsonObject) owned = msg;
        return plans.observe(owned);
    };
    rejects([&] { plans.create(graph); });
    plans.refresh();
    auto *stale = catalog();
    auto old = source;
    --old.revision;
    json_object_set_object_member(stale, "context", old.encode());
    assert(!receive(stale) && !plans.loaded() && plans.busy());
    assert(receive(catalog()) && plans.loaded() && plans.catalog().size() == 1);
    auto read = [&] {
        plans.review("p");
        assert(receive(view()) && plans.reviewed().empty() && sent.back() == "plan_proof_read");
        rejects([&] { plans.offer(other.address()); });
        assert(receive(page(0)) && plans.reviewed().empty());
        assert(receive(page(1)) && plans.reviewed() == "p" && !plans.busy());
        assert(plans.detail().find("Verify the result") != string::npos);
    };
    read();
    rejects([&] { plans.offer(plans.address()); });
    rejects([&] { plans.offer(R"({"host_id":"other","pane_id":"p","project_id":"wrong","revision":3})"); });
    plans.offer(other.address());
    auto *wrong = offer(1000);
    auto changed = receiver;
    ++changed.revision;
    json_object_set_object_member(wrong, "receiver", changed.encode());
    assert(!receive(wrong) && plans.code().empty() && plans.busy());
    assert(receive(offer(1)) && plans.code() == ticket);
    g_usleep(3000);
    assert(plans.tick() && plans.code().empty());
    plans.offer(other.address());
    assert(receive(offer(300000)) && plans.code() == ticket);
    auto *moved = packet("plan_control_transferred", R"({"plan_id":"p"})");
    json_object_set_object_member(moved, "receiver", receiver.encode());
    assert(receive(moved) && plans.code().empty() && plans.reviewed().empty());
    rejects([&] { plans.offer(other.address()); });
    plans.refresh();
    assert(receive(catalog()));
    plans.review("p");
    assert(receive(view()));
    auto *tampered = page(0);
    json_object_set_string_member(tampered, "digest", string(64, 'f').c_str());
    assert(receive(tampered) && !plans.loaded() && plans.reviewed().empty());
    plans.refresh();
    assert(receive(catalog()));
    plans.create(graph);
    assert(sent.back() == "plan_create");
    assert(receive(packet("plan_result", R"({"status":"plan_saved","plan_id":"p"})")));
    assert(sent.back() == "plan_catalog");
    assert(receive(catalog()));
    rejects([&] { plans.claim("invalid"); });
    plans.claim(ticket);
    auto *result =
        packet("plan_transfer_result", R"({"status":"plan_transfer_claimed","plan_id":"p","code":"wrong"})");
    assert(!plans.observe(result) && plans.busy());
    json_object_set_string_member(result, "code", ticket.c_str());
    assert(receive(result) && sent.back() == "plan_catalog");
}

void recovery() {
    vector<shared_ptr<JsonObject>> sent;
    auto send = [&](JsonObject *o) {
        sent.emplace_back(o, json_object_unref);
        return true;
    };
    Session legacy(source, send);
    assert(!legacy.recovery_supported());
    rejects([&] { legacy.claim_recovery(ticket); });
    auto unscoped = source;
    unscoped.project_id.clear();
    assert(!Session(unscoped, send, true).recovery_supported());

    Session plans(source, send, true);
    auto receive = [&](JsonObject *o) {
        g_autoptr(JsonObject) owned = o;
        return plans.observe(o);
    };
    auto request = [&](const char *type) {
        auto *o = sent.back().get();
        assert(source.matches(o) && text(o, "type") == type);
        if (string_view(type) == "plan_recovery_claim")
            assert(json_object_get_size(o) == 4 && text(o, "code") == ticket);
        else
            assert(json_object_get_size(o) == 5 && text(o, "evidence_digest") == digest &&
                   text(o, "plan_id") == "p");
        auto id = text(o, "request_id");
        assert(g_uuid_string_is_valid(id.c_str()));
        return id;
    };
    auto offered = [&](const string &request_id, const EvaContext &ctx = source) {
        auto *o = packet("plan_recovery_offer", R"({"plan_id":"p"})", ctx);
        json_object_set_string_member(o, "request_id", request_id.c_str());
        json_object_set_string_member(o, "code", ticket.c_str());
        return o;
    };
    auto result = [](const string &key, const char *action, const char *status, const char *plan_id = "p") {
        auto *o = packet("plan_recovery_result");
        json_object_set_string_member(o, "request_id", key.c_str());
        json_object_set_string_member(o, "action", action);
        json_object_set_string_member(o, "status", status);
        if (plan_id)
            json_object_set_string_member(o, "plan_id", plan_id);
        else
            json_object_set_null_member(o, "plan_id");
        return o;
    };
    assert(sent.empty() && plans.recovery_supported());
    plans.refresh();
    assert(receive(catalog()));
    rejects([&] { plans.export_recovery(); });
    rejects([&] { plans.cancel_recovery(); });
    plans.review("p");
    assert(receive(view()) && receive(page(0)));
    rejects([&] { plans.export_recovery(); });
    assert(receive(page(1)));
    plans.export_recovery();
    auto create = request("plan_recovery_export");
    rejects([&] { plans.cancel_recovery(); });
    assert(!receive(offered(create, receiver)) && !receive(offered("stale")));
    auto *other = offered(create);
    json_object_set_string_member(other, "plan_id", "other");
    assert(!receive(other) && plans.busy() && plans.recovery_code().empty());
    assert(receive(offered(create)) && plans.recovery_code() == ticket && plans.code().empty());

    // A transfer's short lifetime must not expire the durable recovery code.
    Session destination(receiver, send, true);
    plans.offer(destination.address());
    assert(receive(offer(1)));
    g_usleep(3000);
    assert(plans.tick() && plans.code().empty() && plans.recovery_code() == ticket);
    plans.cancel_recovery();
    auto revoke = request("plan_recovery_cancel");
    assert(revoke != create && !receive(offered(create)));
    assert(!receive(result(revoke, "export", "plan_recovery_cancelled")));
    assert(!receive(result(revoke, "cancel", "plan_recovery_cancelled", "other")) && plans.busy());
    assert(receive(result(revoke, "cancel", "plan_recovery_cancelled")));
    assert(!plans.busy() && plans.recovery_code().empty() && plans.reviewed() == "p");
    rejects([&] { plans.claim_recovery(string(32, 'B')); });
    rejects([&] { plans.claim_recovery(ticket + "0"); });
    plans.claim_recovery(ticket);
    auto claim = request("plan_recovery_claim");
    assert(receive(result(claim, "claim", "plan_recovery_owner_connected", nullptr)));
    assert(plans.loaded() && !plans.busy() && plans.status().find("connected") != string::npos);
    plans.claim_recovery(ticket);
    auto retry = request("plan_recovery_claim");
    assert(retry != claim && !receive(result(claim, "claim", "plan_recovered")));
    assert(receive(result(retry, "claim", "plan_recovered")));
    assert(text(sent.back().get(), "type") == "plan_catalog" && plans.reviewed().empty());
    assert(receive(catalog()) && plans.loaded() && !plans.busy() && plans.catalog().size() == 1);
    assert(!receive(result(retry, "claim", "plan_recovered")));

    plans.review("p");
    assert(receive(view()) && receive(page(0)) && receive(page(1)));
    plans.export_recovery();
    auto *bad = offered(request("plan_recovery_export"));
    json_object_set_string_member(bad, "code", "bad");
    assert(receive(bad) && plans.recovery_code().empty() && !plans.loaded());
}

const string retirement(64, 'b'), report(64, 'c'), retention(64, 'd');

JsonObject *finished(JsonObject *o, bool verified = true) {
    auto *nodes = json_object_get_array_member(o, "nodes");
    auto count = json_array_get_length(nodes);
    bool proof = text(o, "type") == "plan_proof_page";
    if (!proof)
        json_object_set_string_member(o, "retirement_digest", retirement.c_str());
    for (unsigned i = 0; i < count; ++i) {
        auto *node = json_array_get_object_element(nodes, i);
        auto id = text(node, "node_id");
        json_object_set_string_member(node, "state", "completed");
        json_object_set_string_member(node, "operation_id", ("op-" + id).c_str());
        if (!proof)
            continue;
        auto *evidence = json_object_new();
        json_object_set_object_member(node, "proof", evidence);
        json_object_set_object_member(evidence, "origin", source.encode());
        json_object_set_string_member(evidence, "task_id", id.c_str());
        json_object_set_string_member(evidence, "owner_state", "succeeded");
        json_object_set_int_member(evidence, "report_revision", 2);
        auto *receipt = json_object_new();
        json_object_set_object_member(evidence, "receipt", receipt);
        json_object_set_string_member(receipt, "executor", source.host_id.c_str());
        json_object_set_string_member(receipt, "reference", id.c_str());
        json_object_set_boolean_member(receipt, "verified", verified);
    }
    return o;
}
JsonObject *preview(const string &expected = retirement) {
    auto *o = packet("plan_report_retention_review", R"({"plan_id":"p"})");
    json_object_set_string_member(o, "retirement_digest", expected.c_str());
    json_object_set_string_member(o, "report_digest", report.c_str());
    json_object_set_string_member(o, "retention_digest", retention.c_str());
    return o;
}
JsonObject *result(const char *action, const char *status) {
    auto *o = packet("plan_report_change_result", R"({"plan_id":"p"})");
    json_object_set_string_member(o, "action", action);
    json_object_set_string_member(o, "status", status);
    return o;
}

JsonObject *modern(bool proof, bool failed = false, bool dependent = false) {
    auto *o = view();
    if (proof) {
        json_object_set_string_member(o, "type", "plan_repair_proof_page");
        json_object_set_int_member(o, "offset", 0);
        json_object_set_null_member(o, "next_offset");
        json_object_set_string_member(o, "digest", digest.c_str());
        json_object_set_string_member(o, "repair_snapshot", report.c_str());
        json_object_set_array_member(o, "prepared_goal_checks", json_array_new());
        json_object_set_array_member(o, "repair_failures", json_array_new());
    }
    if (failed || dependent) {
        auto *nodes = json_object_get_array_member(o, "nodes");
        auto *n = json_array_get_object_element(nodes, 0);
        json_object_set_string_member(n, "state", failed ? "failed" : "completed");
        json_object_set_string_member(n, "operation_id", "op");
        if (dependent)
            json_object_set_string_member(json_array_get_object_element(nodes, 1), "state", "ready");
        if (proof) {
            auto *p = json_object_new();
            json_object_set_object_member(n, "proof", p);
            json_object_set_object_member(p, "origin", source.encode());
            json_object_set_string_member(p, "owner_state", failed ? "failed" : "succeeded");
            json_object_set_string_member(p, "task_id", "one");
            json_object_set_int_member(p, "report_revision", 5);
            auto *r = json_object_new();
            json_object_set_object_member(p, "receipt", r);
            json_object_set_string_member(r, "executor", "desktop");
            json_object_set_string_member(r, "reference", "one");
            json_object_set_boolean_member(r, "verified", !failed);
            auto *check = json_object_new();
            json_object_set_string_member(check, "operation_id", "op");
            json_object_set_string_member(check, "node_id", "inspect");
            json_object_set_string_member(check, "verdict", "matched");
            json_array_add_object_element(json_object_get_array_member(o, "prepared_goal_checks"), check);
            if (failed) {
                auto *f = json_object_new();
                json_object_set_string_member(f, "operation_id", "op");
                json_object_set_string_member(f, "node_id", "inspect");
                json_object_set_string_member(f, "repair_digest", retention.c_str());
                json_object_set_int_member(f, "validation_attempt", 2);
                json_object_set_int_member(f, "exit_code", 17);
                json_array_add_object_element(json_object_get_array_member(o, "repair_failures"), f);
            }
        }
    }
    return o;
}
JsonObject *draft_reply(const string &request, bool dependent = false) {
    auto *reply = packet(
        "plan_node_preparation_result",
        R"({"plan_id":"p","node_id":"inspect","status":"plan_node_prepared","prepared":{"selection_id":"selection","proposal_id":"proposal","title":"Inspect a local file","goal":"Plan role: research\nPlan task: Inspect a local file"}})");
    json_object_set_string_member(reply, "request_id", request.c_str());
    json_object_set_string_member(reply, "evidence_digest", digest.c_str());
    if (dependent) {
        auto *p = json_object_get_object_member(reply, "prepared");
        json_object_set_string_member(reply, "node_id", "verify");
        json_object_set_string_member(p, "title", "Verify the result");
        json_object_set_string_member(
            p, "goal",
            "Verified plan prerequisites\n"
            R"([{"node_id":"inspect","operation_id":"op","task_id":"one","executor":"desktop","report_revision":5}])"
            "\n\nPlan role: testing\nPlan task: Verify the result");
    }
    return reply;
}
void actions_protocol() {
    vector<shared_ptr<JsonObject>> sent;
    Session s(
        source,
        [&](JsonObject *o) {
            sent.emplace_back(o, json_object_unref);
            assert(source.matches(o));
            return true;
        },
        true, true, true);
    auto receive = [&](JsonObject *m) {
        g_autoptr(JsonObject) owned = m;
        return s.observe(m);
    };
    auto last = [&] { return sent.back().get(); };
    auto load = [&](bool failure = false, bool dependent = false) {
        s.refresh();
        assert(receive(catalog()));
        s.review("p");
        assert(receive(modern(false, failure, dependent)) && s.ready_nodes().empty());
        assert(text(last(), "type") == "plan_repair_proof_read" &&
               !json_object_has_member(last(), "repair_snapshot"));
        assert(!receive(page(0)) && s.busy());
        assert(receive(modern(true, failure, dependent)) && !s.busy() && s.reviewed() == "p");
    };
    load();
    assert(s.ready_nodes() == vector<string>{"inspect"});
    rejects([&] { s.prepare("verify"); });
    rejects([&] { s.propose_repair("inspect", retention); });
    s.prepare("inspect");
    auto first = text(last(), "request_id");
    assert(!first.empty() && text(last(), "type") == "plan_prepare_node" &&
           text(last(), "evidence_digest") == digest);
    assert(!receive(draft_reply("stale")) && s.busy());
    assert(receive(draft_reply(first)) && s.draft().selection == "selection" && !s.busy());
    rejects([&] { s.approve("different"); });
    s.forget_draft();
    rejects([&] { s.approve("selection"); });
    s.prepare("inspect");
    assert(first != text(last(), "request_id"));
    assert(!receive(draft_reply(first)) && s.draft().selection.empty());
    auto *bad = draft_reply(text(last(), "request_id"));
    json_object_set_string_member(json_object_get_object_member(bad, "prepared"), "goal", "Another goal");
    assert(receive(bad) && !s.loaded() && s.draft().selection.empty());
    load();
    s.prepare("inspect");
    bad = draft_reply(text(last(), "request_id"));
    json_object_set_string_member(json_object_get_object_member(bad, "prepared"), "title", "Another title");
    assert(receive(bad) && !s.loaded());
    load();
    s.prepare("inspect");
    bad = draft_reply(text(last(), "request_id"));
    json_object_set_string_member(bad, "evidence_digest", retirement.c_str());
    assert(receive(bad) && !s.loaded());
    load(false, true);
    assert(s.ready_nodes() == vector<string>{"verify"} &&
           s.detail().find("saved goal matched") != string::npos);
    s.prepare("verify");
    assert(receive(draft_reply(text(last(), "request_id"), true)) && s.draft().node == "verify");
    s.approve(s.draft().selection);
    assert(s.draft().selection.empty() && text(last(), "type") == "plan_approve_selected" &&
           text(last(), "selection_id") == "selection" && json_object_get_size(last()) == 3);
    rejects([&] { s.approve("selection"); });
    assert(
        !receive(packet("plan_approval_result", R"({"selection_id":"different","status":"handoff_sent"})")) &&
        s.busy());
    assert(receive(packet("plan_approval_result",
                          R"({"selection_id":"selection","proposal_id":"other","status":"handoff_sent"})")));
    assert(!s.loaded() && s.status().find("Handoff sent") == string::npos);
    load(true);
    assert(s.ready_nodes().empty() && s.repairs().at(0).exit_code == 17);
    rejects([&] { s.propose_repair("inspect", report); });
    s.propose_repair("inspect", retention);
    assert(text(last(), "type") == "plan_repair_propose_reviewed" &&
           text(last(), "repair_digest") == retention && text(last(), "node_id") == "inspect" &&
           text(last(), "evidence_digest") == digest);
    auto count = sent.size();
    assert(!receive(packet("cognition_proposal")) && s.busy());
    assert(!receive(packet("plan_result", R"({"plan_id":"other","status":"plan_repair_proposed"})")));
    assert(receive(packet("plan_result", R"({"plan_id":"p","status":"plan_repair_proposed"})")) &&
           !s.loaded());
    assert(s.status().find("Needs you") != string::npos && sent.size() == count && s.repairs().empty());
}

void retirement_protocol() {
    vector<shared_ptr<JsonObject>> sent;
    auto send = [&](JsonObject *o) {
        assert(source.matches(o));
        sent.emplace_back(o, json_object_unref);
        return true;
    };
    auto request = [&](const string &type) {
        auto *o = sent.back().get();
        assert(text(o, "type") == type);
        if (type != "plan_catalog")
            assert(text(o, "plan_id") == "p");
        return o;
    };
    Session plans(source, send, true, true);
    auto receive = [&](JsonObject *packet) {
        g_autoptr(JsonObject) owned = packet;
        return plans.observe(packet);
    };
    auto review = [&](bool verified = true) {
        plans.refresh();
        assert(receive(catalog()));
        plans.review("p");
        assert(receive(finished(view())) && receive(finished(page(0))));
        assert(!plans.can_retire() && !plans.can_seal());
        rejects([&] { plans.retire(); });
        rejects([&] { plans.seal(); });
        assert(receive(finished(page(1), verified)));
        assert(plans.can_retire() == verified && plans.can_seal() == verified);
    };

    review(false);
    assert(!plans.loaded() && plans.reviewed().empty());
    review();
    plans.seal();
    assert(text(request("plan_report_seal"), "evidence_digest") == digest);
    rejects([&] { plans.seal(); });
    assert(!receive(result("retire_retaining", "plan_retired_report_retained")) && plans.busy());
    assert(receive(result("seal", "plan_report_sealed")) && !plans.busy());
    assert(plans.can_retire() && plans.retention_digest().empty());
    rejects([&] { plans.retire_retaining(retention); });
    plans.preview_retention();
    request("plan_report_retention_preview");
    assert(receive(result("preview_retention", "plan_report_not_found")) && plans.can_seal());
    plans.preview_retention();
    assert(receive(preview(digest)) && !plans.loaded());
    rejects([&] { plans.retire_retaining(retention); });

    review();
    plans.preview_retention();
    auto *other = preview();
    json_object_set_object_member(other, "context", receiver.encode());
    assert(!receive(other) && plans.busy());
    assert(receive(preview()) && plans.retention_digest() == retention && plans.report_digest() == report);
    rejects([&] { plans.retire_retaining(digest); });
    // A different request invalidates the exact approval, even for this plan.
    plans.seal();
    assert(receive(result("seal", "plan_report_sealed")));
    assert(plans.retention_digest().empty() && plans.report_digest().empty());
    rejects([&] { plans.retire_retaining(retention); });
    plans.preview_retention();
    assert(receive(preview()));
    plans.retire_retaining(retention);
    assert(text(request("plan_retire_retaining_report"), "retention_digest") == retention);
    assert(plans.retention_digest().empty() && !plans.can_retire());
    auto count = sent.size();
    assert(!receive(packet("plan_result", R"({"plan_id":"p","status":"plan_retired"})")));
    assert(receive(result("retire_retaining", "plan_report_retention_not_prepared")));
    assert(sent.size() == count && !plans.loaded()); // no ordinary retirement fallback

    review();
    plans.preview_retention();
    assert(receive(preview()));
    plans.retire_retaining(retention);
    assert(receive(result("retire_retaining", "plan_retired_report_retained")));
    request("plan_catalog");
    assert(receive(packet("plan_catalog", R"({"plans":[]})")));
    assert(plans.loaded() && plans.catalog().empty() &&
           plans.status().find("report retained") != string::npos);

    // Ordinary retirement remains available without report support, even
    // for a never-started plan, but only with the current retirement digest.
    Session legacy(source, send);
    auto deliver = [&](JsonObject *packet) {
        g_autoptr(JsonObject) owned = packet;
        assert(legacy.observe(packet));
    };
    legacy.refresh();
    deliver(catalog());
    legacy.review("p");
    auto *draft = view();
    json_object_set_string_member(draft, "retirement_digest", retirement.c_str());
    deliver(draft);
    deliver(page(0));
    deliver(page(1));
    assert(legacy.can_retire() && !legacy.can_seal());
    rejects([&] { legacy.seal(); });
    rejects([&] { legacy.preview_retention(); });
    legacy.retire();
    assert(text(request("plan_retire"), "digest") == retirement);
    deliver(packet("plan_result", R"({"plan_id":"p","status":"plan_retired"})"));
    request("plan_catalog");
    deliver(packet("plan_catalog", R"({"plans":[]})"));
    assert(legacy.loaded() && legacy.reviewed().empty());
}

GtkWidget *find(GtkWidget *root, const char *name) {
    if ((GTK_IS_BUTTON(root) && g_strcmp0(gtk_button_get_label(GTK_BUTTON(root)), name) == 0) ||
        (GTK_IS_ENTRY(root) && g_strcmp0(gtk_entry_get_placeholder_text(GTK_ENTRY(root)), name) == 0))
        return root;
    for (auto *w = gtk_widget_get_first_child(root); w; w = gtk_widget_get_next_sibling(w))
        if (auto *match = find(w, name))
            return match;
    return nullptr;
}
GtkWindow *child(GtkWindow *parent) {
    auto *list = gtk_window_get_toplevels();
    GtkWindow *result = nullptr;
    for (guint i = 0; i < g_list_model_get_n_items(list); ++i) {
        g_autoptr(GtkWindow) item = GTK_WINDOW(g_list_model_get_item(list, i));
        if (gtk_window_get_transient_for(item) == parent) {
            assert(!result);
            result = item;
        }
    }
    return result;
}
void node_gui() {
    if (!gtk_init_check())
        return;
    auto *parent = GTK_WINDOW(gtk_window_new());
    vector<string> sent;
    string request;
    auto link = make_shared<EvaChannel>(
        source,
        [&](JsonObject *o) {
            sent.push_back(text(o, "type"));
            if (sent.back() == "plan_prepare_node")
                request = text(o, "request_id");
            return true;
        },
        true, true, true);
    eva_plans(parent, link);
    auto *panel = child(parent);
    auto *w = GTK_WIDGET(panel);
    auto accept = [&](JsonObject *msg) {
        g_autoptr(JsonObject) owned = msg;
        link->receive(msg);
    };
    auto click = [](GtkWidget *w, const char *name) {
        auto *button = find(w, name);
        assert(button && gtk_widget_is_sensitive(button) && gtk_widget_get_visible(button));
        g_signal_emit_by_name(button, "clicked");
    };
    auto prepare = [&] {
        accept(catalog());
        click(w, "Review");
        accept(modern(false));
        accept(modern(true));
        click(w, "Prepare task draft");
        assert(sent.back() == "plan_prepare_node");
        accept(draft_reply(request));
        click(w, "Review draft…");
    };
    prepare();
    auto count = sent.size();
    click(GTK_WIDGET(child(panel)), "Cancel");
    assert(sent.size() == count);
    click(w, "Review draft…");
    auto *moved = packet("plan_control_transferred", R"({"plan_id":"p"})");
    json_object_set_object_member(moved, "receiver", receiver.encode());
    accept(moved);
    click(GTK_WIDGET(child(panel)), "Approve handoff");
    assert(sent.size() == count && !find(w, "Review draft…"));
    click(w, "Refresh");
    prepare();
    count = sent.size();
    click(GTK_WIDGET(child(panel)), "Approve handoff");
    assert(sent.size() == count + 1 && sent.back() == "plan_approve_selected");
    accept(packet("plan_approval_result",
                  R"({"selection_id":"selection","proposal_id":"proposal","status":"handoff_sent"})"));
    assert(!find(w, "Review draft…") && sent.size() == count + 1);
    click(w, "Refresh");
    accept(catalog());
    click(w, "Review");
    accept(modern(false, true));
    accept(modern(true, true));
    count = sent.size();
    click(w, "Prepare repair proposal…");
    click(GTK_WIDGET(child(panel)), "Cancel");
    assert(sent.size() == count);
    click(w, "Prepare repair proposal…");
    click(GTK_WIDGET(child(panel)), "Request proposal");
    assert(sent.size() == count + 1 && sent.back() == "plan_repair_propose_reviewed");
    accept(packet("plan_result", R"({"plan_id":"p","status":"plan_repair_proposed"})"));
    assert(sent.size() == count + 1);
    link->invalidate();
    assert(!child(parent));
    gtk_window_destroy(parent);
}

void gui() {
    if (!gtk_init_check())
        return;
    auto *parent = GTK_WINDOW(gtk_window_new());
    vector<string> sent;
    auto channel = make_shared<EvaChannel>(source, [&](JsonObject *o) {
        sent.push_back(text(o, "type"));
        return true;
    });
    eva_plans(parent, channel);
    eva_plans(parent, channel);
    auto *panel = child(parent);
    assert(panel && sent == vector<string>{"plan_catalog"});
    g_autoptr(JsonObject) initial = catalog();
    channel->receive(initial);
    auto *w = GTK_WIDGET(panel);
    gtk_editable_set_text(GTK_EDITABLE(find(w, "Task ID")), "t");
    gtk_editable_set_text(GTK_EDITABLE(find(w, "Task description")), "Draft only");
    g_signal_emit_by_name(find(w, "Review plan"), "clicked");
    auto *prompt = child(panel);
    assert(prompt && sent.size() == 1);
    g_signal_emit_by_name(find(GTK_WIDGET(prompt), "Cancel"), "clicked");
    assert(sent.size() == 1);
    g_signal_emit_by_name(find(w, "Review plan"), "clicked");
    g_signal_emit_by_name(find(GTK_WIDGET(child(panel)), "Save plan"), "clicked");
    assert(sent.size() == 2 && sent.back() == "plan_create");
    channel->invalidate();
    assert(!child(parent));

    string request;
    auto transmit = [&](JsonObject *o) {
        sent.push_back(text(o, "type"));
        if (json_object_has_member(o, "request_id"))
            request = text(o, "request_id");
        return true;
    };
    auto legacy = make_shared<EvaChannel>(source, transmit, false);
    eva_plans(parent, legacy);
    assert(!find(GTK_WIDGET(child(parent)), "Recover plan"));
    assert(!find(GTK_WIDGET(child(parent)), "Saved reports"));
    legacy->invalidate();
    auto modern = make_shared<EvaChannel>(source, transmit, true);
    eva_plans(parent, modern);
    panel = child(parent);
    w = GTK_WIDGET(panel);
    auto reply = [&](JsonObject *o) {
        g_autoptr(JsonObject) owned = o;
        modern->receive(o);
    };
    auto click = [](GtkWidget *root, const char *title) {
        auto *button = find(root, title);
        assert(button && gtk_widget_is_sensitive(button));
        g_signal_emit_by_name(button, "clicked");
    };
    reply(catalog());
    assert(!gtk_widget_is_sensitive(find(w, "Create recovery code")));
    click(w, "Review");
    reply(view());
    reply(page(0));
    reply(page(1));
    auto count = sent.size();
    click(w, "Create recovery code");
    auto *late = find(GTK_WIDGET(child(panel)), "Issue code");
    g_object_ref(late);
    click(GTK_WIDGET(child(panel)), "Cancel");
    g_signal_emit_by_name(late, "clicked");
    g_object_unref(late);
    assert(sent.size() == count);
    click(w, "Create recovery code");
    click(GTK_WIDGET(child(panel)), "Issue code");
    assert(sent.back() == "plan_recovery_export");
    auto *issued = packet("plan_recovery_offer", R"({"plan_id":"p"})");
    json_object_set_string_member(issued, "request_id", request.c_str());
    json_object_set_string_member(issued, "code", ticket.c_str());
    reply(issued);
    click(w, "Revoke recovery code");
    assert(sent.size() == count + 1);
    click(GTK_WIDGET(child(panel)), "Revoke code");
    assert(sent.back() == "plan_recovery_cancel");
    auto *revoked = packet("plan_recovery_result",
                           R"({"plan_id":"p","action":"cancel","status":"plan_recovery_cancelled"})");
    json_object_set_string_member(revoked, "request_id", request.c_str());
    reply(revoked);
    auto *input = GTK_EDITABLE(find(w, "Recovery code"));
    assert(!gtk_widget_is_sensitive(find(w, "Recover plan")));
    gtk_editable_set_text(input, ticket.c_str());
    click(w, "Recover plan");
    gtk_editable_set_text(input, string(32, 'e').c_str());
    click(GTK_WIDGET(child(panel)), "Take control");
    assert(sent.size() == count + 2);
    click(w, "Recover plan");
    click(GTK_WIDGET(child(panel)), "Take control");
    assert(sent.back() == "plan_recovery_claim" && !*gtk_editable_get_text(input));
    // The coordinator withdraws all sensitive surfaces together on lock.
    // A queued confirmation must not revive an operation from this revision.
    auto *denied = packet("plan_recovery_result",
                          R"({"plan_id":null,"action":"claim","status":"plan_recovery_owner_connected"})");
    json_object_set_string_member(denied, "request_id", request.c_str());
    reply(denied);
    gtk_editable_set_text(input, ticket.c_str());
    click(w, "Recover plan");
    auto *held = find(GTK_WIDGET(child(panel)), "Take control");
    g_object_ref(held);
    auto total = sent.size();
    auto *withdrawal = json_object_new();
    json_object_set_string_member(withdrawal, "type", "dialogue_history_withdrawn");
    json_object_set_string_member(withdrawal, "reason", "desktop_locked_or_unknown");
    reply(withdrawal);
    assert(!modern->active() && !child(parent) && !gtk_widget_get_mapped(held));
    g_signal_emit_by_name(held, "clicked");
    g_object_unref(held);
    assert(sent.size() == total);

    auto reports = make_shared<EvaChannel>(source, transmit, true, true);
    eva_plans(parent, reports);
    panel = child(parent);
    w = GTK_WIDGET(panel);
    auto accept = [&](JsonObject *o) {
        g_autoptr(JsonObject) owned = o;
        reports->receive(o);
    };
    accept(catalog());
    assert(find(w, "Saved reports") && !gtk_widget_get_visible(find(w, "Retire plan…")));
    click(w, "Review");
    accept(finished(view()));
    accept(finished(page(0)));
    assert(!gtk_widget_get_visible(find(w, "Seal report…")));
    accept(finished(page(1)));
    assert(gtk_widget_get_visible(find(w, "Retire plan…")));
    click(w, "Retire plan…");
    auto *retire_prompt = GTK_WIDGET(child(panel));
    assert(gtk_window_get_focus(GTK_WINDOW(retire_prompt)) == find(retire_prompt, "Cancel"));
    auto sent_before = sent.size();
    click(retire_prompt, "Cancel");
    assert(sent.size() == sent_before);
    click(w, "Seal report…");
    assert(sent.size() == sent_before);
    click(GTK_WIDGET(child(panel)), "Seal report");
    assert(sent.back() == "plan_report_seal");
    accept(result("seal", "plan_report_sealed"));
    click(w, "Preview retention");
    assert(sent.back() == "plan_report_retention_preview");
    accept(preview());
    assert(gtk_widget_get_visible(find(w, "Retire and keep report…")));
    assert(!gtk_widget_get_visible(find(w, "Retire plan…")));
    click(w, "Retire and keep report…");
    sent_before = sent.size();
    // A transfer while confirmation is open cancels the reviewed operation.
    auto *moved = packet("plan_control_transferred", R"({"plan_id":"p"})");
    json_object_set_object_member(moved, "receiver", receiver.encode());
    accept(moved);
    click(GTK_WIDGET(child(panel)), "Retire and keep report");
    assert(sent.size() == sent_before);
    assert(!gtk_widget_get_visible(find(w, "Retire and keep report…")));
    click(w, "Saved reports");
    assert(child(panel));
    reports->invalidate();
    assert(!child(parent));
    gtk_window_destroy(parent);
}
} // namespace

int main() {
    assert(decode(encode(graph)) == graph);
    rejects([] { encode({}); });
    rejects([] {
        auto g = graph;
        g[1].id = g[0].id;
        encode(g);
    });
    rejects([] {
        auto g = graph;
        g[0].role = "other";
        encode(g);
    });
    rejects([] {
        auto g = graph;
        g[0].dependencies = {"verify"};
        encode(g);
    });
    rejects([] {
        auto g = graph;
        g[1].dependencies = {"inspect", "inspect"};
        encode(g);
    });
    rejects([] {
        auto g = graph;
        g[0].dependencies = {"missing"};
        encode(g);
    });
    rejects([] {
        auto g = graph;
        g[0].description = string(4097, 'x');
        encode(g);
    });
    rejects([] {
        auto g = graph;
        g[0].id = "a\nb";
        encode(g);
    });
    rejects([] {
        decode(
            R"({"schema_version":1,"tasks":[],"tasks":[{"id":"a","role":"coding","description":"hi","dependencies":[]}]})");
    });
    protocol();
    recovery();
    actions_protocol();
    retirement_protocol();
    gui();
    node_gui();
}
