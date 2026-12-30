// All traffic is confined to this test's private local mock. No graphical
// session or pre-existing coordinator is required.
#include "eva_link.hpp"
#include <cassert>
#include <cerrno>
#include <cstring>
#include <json-glib/json-glib.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

using namespace temper;
using namespace std;

namespace {
string frame(const string &data) {
    auto len = GUINT32_TO_BE(guint32(data.size()));
    return string(reinterpret_cast<const char *>(&len), 4) + data;
}
string value(JsonObject *obj, const char *key) {
    return json_object_get_string_member(obj, key);
}
string features(unsigned count) {
    assert(count == 10 || count == 16 || count == 20 || count == 24);
    string list =
        R"(["withdrawal_resume_v1","dialogue_history_v1","voice_text_v1","cognition_notice_v1","cognition_proposal_v1","cognition_delegation_v1","conversation_context_v1","conversation_transfer_v1","provider_controls_v1","conversation_sources_v1")";
    if (count >= 16) {
        list +=
            R"(,"memory_management_metadata_v1","memory_confidence_v1","workspace_context_v1","memory_typed_v1")";
        if (count == 24)
            list += R"(,"plan_repair_v1")";
        if (count >= 20)
            list +=
                R"(,"retained_plan_reports_v1","plan_report_retention_v1","plan_report_release_v1","plan_recovery_v1","plan_report_recovery_v1")";
        else
            list += R"(,"plan_recovery_v1")";
        list += R"(,"transferred_dialogue_history_v1")";
        if (count == 24)
            list +=
                R"(,"plan_node_preparation_v1","plan_prepared_goal_evidence_v1","plan_repair_evidence_v1")";
    }
    return list + "]";
}
string host_accepted(const string &list) {
    return R"({"type":"host_accepted","boot_id":"boot","session_id":"test-sid","companion_id":"eva","connection_nonce":"current","features":)" +
           list + "}";
}
struct Mock {
    int listener, peer = -1;
    string dir, path, host, buffer, boot;
    uint64_t seq = 0;
    Mock() {
        g_autofree char *name = g_dir_make_tmp("temper-eva-XXXXXX", nullptr);
        assert(name);
        dir = name;
        path = dir + "/eva.sock";
        listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        assert(listener >= 0);
        sockaddr_un endpoint{};
        endpoint.sun_family = AF_UNIX;
        assert(path.size() < sizeof(endpoint.sun_path));
        strcpy(endpoint.sun_path, path.c_str());
        assert(bind(listener, reinterpret_cast<sockaddr *>(&endpoint), sizeof endpoint) == 0);
        assert(chmod(path.c_str(), 0600) == 0);
        assert(listen(listener, 3) == 0);
    }
    ~Mock() {
        drop();
        close(listener);
        unlink(path.c_str());
        rmdir(dir.c_str());
    }
    void drop() {
        if (peer >= 0)
            close(peer);
        peer = -1;
        buffer.clear();
        seq = 0;
    }
    void hello(EvaLink &link, bool modern = false, unsigned feature_count = 24) {
        link.tick();
        peer = accept4(listener, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        assert(peer >= 0 && !link.ready());
        g_autoptr(JsonObject) msg = next(modern ? "hello_with_features" : "hello");
        assert(!link.reports_supported() && !link.plan_actions_supported());
        if (modern) {
            g_autoptr(JsonNode) expected = json_from_string(features(feature_count).c_str(), nullptr);
            assert(expected && json_node_equal(json_object_get_member(msg, "features"), expected));
        } else {
            assert(!json_object_has_member(msg, "features"));
        }
        auto *h = json_object_get_object_member(msg, "host");
        assert(value(h, "id") == host && value(h, "surface_id") == "eva-overlay");
        assert(value(h, "retirement") == "native_presented");
        assert(json_object_get_int_member(h, "incarnation") == 1);
        quiet();
    }
    void transmit(const string &data) {
        assert(send(peer, data.data(), data.size(), MSG_NOSIGNAL) == ssize_t(data.size()));
    }
    void reply(EvaLink &link, const string &data) {
        transmit(frame(data));
        link.tick();
    }
    void accept_host(EvaLink &link, string next_boot = "boot") {
        hello(link);
        boot = std::move(next_boot);
        auto wire = frame("{\"type\":\"accepted\",\"boot_id\":\"" + boot +
                          "\",\"session_id\":\"test-sid\",\"companion_id\":\"eva\"}");
        transmit(wire.substr(0, 3));
        link.tick();
        assert(!link.ready());
        transmit(wire.substr(3));
        link.tick();
        assert(link.ready() && !link.authorized());
    }
    string token(int epoch = 1, const string &who = "") const {
        return "{\"host_id\":\"" + (who.empty() ? host : who) +
               "\",\"incarnation\":1,\"epoch\":" + to_string(epoch) +
               ",\"surface_id\":\"eva-overlay\",\"companion_id\":\"eva\",\"boot_id\":\"" + boot + "\"}";
    }
    void grant(EvaLink &link, const string &token, int rev = 3) {
        reply(link, "{\"type\":\"grant\",\"revision\":" + to_string(rev) + ",\"token\":" + token + "}");
    }
    void quiet() {
        char c;
        assert(buffer.empty() && recv(peer, &c, 1, 0) < 0 && errno == EAGAIN);
    }
    JsonObject *next(const string &type) {
        char chunk[2048];
        auto read_more = [&] {
            auto n = recv(peer, chunk, sizeof(chunk), 0);
            assert(n > 0);
            buffer.append(chunk, n);
        };
        while (buffer.size() < 4)
            read_more();
        guint32 len{};
        memcpy(&len, buffer.data(), 4);
        auto n = GUINT32_FROM_BE(len);
        assert(n && n <= 65536);
        while (buffer.size() < 4 + n)
            read_more();
        g_autoptr(JsonParser) parser = json_parser_new();
        assert(json_parser_load_from_data(parser, buffer.data() + 4, n, nullptr));
        buffer.erase(0, 4 + n);
        auto *env = json_node_get_object(json_parser_get_root(parser));
        assert(json_object_get_size(env) == 7 && value(env, "session_id") == "test-sid");
        assert(json_object_get_int_member(env, "protocol_version") == 1);
        assert(value(env, "boot_id") == (type.starts_with("hello") ? "" : boot));
        if (host.empty())
            host = value(env, "source_id");
        assert(host.starts_with("temper-") && value(env, "source_id") == host);
        assert(uint64_t(json_object_get_int_member(env, "source_seq")) == ++seq);
        assert(value(env, "event_id") == host + "-1-" + to_string(seq));
        auto *body = json_object_get_object_member(env, "body");
        assert(value(body, "type") == type);
        return json_object_ref(body);
    }
};
string ack(const Mock &s, string nonce = "current") {
    return R"("host_id":")" + s.host +
           R"(","incarnation":1,"surface_id":"eva-overlay","connection_nonce":")" + nonce + "\"";
}
void admitted(Mock &s, EvaLink &link, bool activation = true, unsigned count = 24) {
    s.hello(link, true, count);
    s.boot = "boot";
    s.reply(link, host_accepted(features(count)));
    assert(!link.ready() && !link.workspace_ready() && !link.reports_supported() &&
           !link.plan_actions_supported());
    if (!activation)
        return;
    g_autoptr(JsonObject) activate = s.next("activate_host");
    assert(value(activate, "connection_nonce") == "current");
    s.quiet();
    s.reply(link, R"({"type":"host_activated","admission_epoch":3,)" + ack(s) + "}");
    assert(link.workspace_ready() && link.extended_workspace() == (count > 10) &&
           link.reports_supported() == (count >= 20) && link.plan_actions_supported() == (count == 24) &&
           link.ready() && !link.authorized());
}
void workspace() {
    Mock s;
    EvaLink link(s.path, "test-sid");
    int seen = 0;
    link.enable_workspace([&](JsonObject *o) {
        assert(value(o, "type") == "memory_result");
        ++seen;
    });
    link.focus(true);
    g_autoptr(JsonObject) r = json_object_new();
    json_object_set_string_member(r, "type", "context_observed");
    assert(!link.send_workspace(r));
    admitted(s, link);
    assert(link.host_id() == s.host && link.send_workspace(r));
    link.tick();
    for (auto kind : {"focus", "context_observed"}) {
        g_autoptr(JsonObject) msg = s.next("host_metadata");
        assert(json_object_get_int_member(msg, "admission_epoch") == 3 &&
               value(msg, "connection_nonce") == "current");
        assert(value(json_object_get_object_member(msg, "metadata"), "type") == kind);
    }
    json_object_set_string_member(r, "type", "withdraw");
    assert(!link.send_workspace(r));
    json_object_set_string_member(r, "type", "memory_list");
    assert(link.send_workspace(r));
    s.reply(link, R"({"type":"memory_result","status":"failure"})");
    g_autoptr(JsonObject) sent = s.next("memory_list");
    assert(seen == 1);
    link.withdraw();
    g_autoptr(JsonObject) withdrawal = s.next("withdraw_intent");
    assert(json_object_get_null_member(withdrawal, "previous_token"));
    assert(!link.send_workspace(r) && !link.cleared_to_close());
    s.reply(link,
            R"({"type":"withdrawal_ready","intent":1,"retired_token":null,)" + ack(s, "previous") + "}");
    assert(!link.cleared_to_close());
    s.reply(link, R"({"type":"withdrawal_ready","intent":2,"retired_token":null,)" + ack(s) + "}");
    assert(!link.cleared_to_close());
    s.reply(link, R"({"type":"withdrawal_ready","intent":1,"retired_token":null,)" + ack(s) + "}");
    assert(link.cleared_to_close());
}
void clearance() {
    Mock s;
    EvaLink link(s.path, "test-sid");
    link.enable_workspace([](JsonObject *) {});
    admitted(s, link);
    s.reply(link, R"({"type":"prepare","epoch":1})");
    g_autoptr(JsonObject) prepared = s.next("prepared");
    s.reply(link, R"({"type":"prepare","epoch":2})");
    g_autoptr(JsonObject) newer = s.next("prepared");
    s.reply(link, R"({"type":"prepare","epoch":1})");
    s.quiet();
    // Drop just before the actual grant. A revoke on the new connection
    // triggers a fresh clearance but never grants permission to draw.
    s.drop();
    link.tick();
    assert(!link.ready());
    g_usleep(1050000);
    admitted(s, link, false);
    g_autoptr(JsonObject) activate = s.next("activate_host");
    s.reply(link, R"({"type":"revoke","token":)" + s.token() + "}");
    assert(!link.retiring());
    s.reply(link, R"({"type":"revoke","token":)" + s.token(2) + "}");
    s.reply(
        link,
        R"({"type":"operation_error","operation":"host_activate","reason":"old_surface_clearance_required"})");
    auto key = link.pending_key();
    assert(!key.empty() && !link.authorized() && !link.workspace_ready());
    link.retired(key, 8);
    link.tick();
    g_autoptr(JsonObject) proof = s.next("retired");
    s.reply(link, R"({"type":"retirement_accepted","token":)" + s.token(2) + "}");
    g_autoptr(JsonObject) retry = s.next("activate_host");
    s.reply(link, R"({"type":"host_activated","admission_epoch":1,)" + ack(s) + "}");
    assert(link.workspace_ready() && !link.authorized());
    s.reply(link, R"({"type":"prepare","epoch":3})");
    g_autoptr(JsonObject) again = s.next("prepared");
    s.grant(link, s.token(3));
    assert(link.authorized());
    s.reply(link, R"({"type":"prepare","epoch":4})");
    s.quiet();
    link.withdraw();
    g_autoptr(JsonObject) intent = s.next("withdraw_intent");
    assert(json_object_get_int_member(json_object_get_object_member(intent, "previous_token"), "epoch") == 3);
    s.reply(link, R"({"type":"revoke","token":)" + s.token(3) + "}");
    link.retired(link.pending_key(), 9);
    link.tick();
    g_autoptr(JsonObject) clear = s.next("retired");
    s.reply(link, R"({"type":"retirement_accepted","token":)" + s.token(3) + "}");
    s.reply(link,
            R"({"type":"withdrawal_ready","intent":1,"retired_token":)" + s.token() + "," + ack(s) + "}");
    assert(!link.cleared_to_close());
    s.reply(link,
            R"({"type":"withdrawal_ready","intent":1,"retired_token":)" + s.token(3) + "," + ack(s) + "}");
    assert(link.cleared_to_close());
}
void queued_grant() {
    Mock s;
    EvaLink link(s.path, "test-sid");
    link.enable_workspace([](JsonObject *) {});
    admitted(s, link);
    s.reply(link, R"({"type":"prepare","epoch":1})");
    g_autoptr(JsonObject) first = s.next("prepared");
    s.grant(link, s.token());
    s.reply(link, R"({"type":"revoke","token":)" + s.token() + "}");
    auto original = link.pending_key();
    link.retired(original, 1);
    link.tick();
    g_autoptr(JsonObject) sent = s.next("retired");
    s.reply(link, R"({"type":"prepare","epoch":2})");
    g_autoptr(JsonObject) second = s.next("prepared");
    link.withdraw();
    g_autoptr(JsonObject) intent = s.next("withdraw_intent");
    s.grant(link, s.token(2), 4);
    assert(!link.authorized());
    s.reply(link, R"({"type":"revoke","token":)" + s.token(2) + "}");
    assert(link.pending_key().empty());
    s.reply(link, R"({"type":"retirement_accepted","token":)" + s.token() + "}");
    auto fresh = link.pending_key();
    assert(!fresh.empty() && fresh != original);
    s.reply(link,
            R"({"type":"withdrawal_ready","intent":1,"retired_token":)" + s.token() + "," + ack(s) + "}");
    link.retired(fresh, 2);
    link.tick();
    g_autoptr(JsonObject) clear = s.next("retired");
    s.reply(link, R"({"type":"retirement_accepted","token":)" + s.token(2) + "}");
    assert(!link.cleared_to_close());
    s.reply(link,
            R"({"type":"withdrawal_ready","intent":1,"retired_token":)" + s.token(2) + "," + ack(s) + "}");
    assert(link.cleared_to_close());
}
void stalled_retirement() {
    Mock s;
    EvaLink link(s.path, "test-sid");
    link.enable_workspace([](JsonObject *) {});
    admitted(s, link);
    s.reply(link, R"({"type":"prepare","epoch":1})");
    g_autoptr(JsonObject) prepared = s.next("prepared");
    s.grant(link, s.token());
    link.withdraw();
    g_autoptr(JsonObject) intent = s.next("withdraw_intent");
    s.reply(link, R"({"type":"revoke","token":)" + s.token() + "}");
    auto old = link.pending_key();
    link.retired(old, 1);
    link.tick();
    g_autoptr(JsonObject) sent = s.next("retired");
    g_usleep(5100000);
    link.tick();
    assert(!link.ready() && link.retiring() && !link.cleared_to_close());
    s.drop();
    g_usleep(1050000);
    admitted(s, link, false);
    g_autoptr(JsonObject) retry = s.next("withdraw_intent");
    assert(!link.pending_key().empty() && link.pending_key() != old);
    link.retired(old, 2);
    link.tick();
    s.quiet();
    link.retired(link.pending_key(), 3);
    link.tick();
    g_autoptr(JsonObject) proof = s.next("retired");
    s.reply(link, R"({"type":"retirement_accepted","token":)" + s.token() + "}");
    assert(!link.cleared_to_close());
    s.drop();
    link.tick();
    assert(link.cleared_to_close());
}
void reject(Mock &s, EvaLink &link, unsigned count) {
    s.hello(link, true, count);
    // A second stale rejection on the closing socket must not skip a tier.
    auto wire = frame(R"({"type":"rejected","reason":"invalid_schema"})");
    s.transmit(wire + wire);
    link.tick();
    assert(!link.ready() && !link.reports_supported() && !link.plan_actions_supported());
    s.drop();
    g_usleep(1050000);
}
void report_workspace(unsigned count) {
    Mock s;
    EvaLink link(s.path, "test-sid");
    vector<string> received;
    link.enable_workspace([&](JsonObject *message) { received.push_back(value(message, "type")); });
    if (count < 24)
        reject(s, link, 24);
    if (count < 20)
        reject(s, link, 20);
    if (count < 16)
        reject(s, link, 16);
    admitted(s, link, true, count);
    g_autoptr(JsonObject) body = json_object_new();
    auto send = [&](const char *kind, bool allowed) {
        json_object_set_string_member(body, "type", kind);
        assert(link.send_workspace(body) == allowed);
        link.tick();
        if (allowed)
            json_object_unref(s.next(kind));
        s.quiet();
    };
    send("plan_report_catalog", false); // Missing required context.
    json_object_set_object_member(body, "context", json_object_new());
    send("plan_retire", true);
    send("plan_proof_read", true);
    send("plan_prepare_node", false); // An empty object is not a project context.
    send("plan_select_reviewed", false);
    send("plan_approve_selected", false);
    string context = R"({"host_id":")" + s.host +
                     R"(","pane_id":"pane","project_id":"project","task_id":null,"revision":2})";
    g_autoptr(JsonNode) scope = json_from_string(context.c_str(), nullptr);
    json_object_set_object_member(body, "context", json_node_dup_object(scope));
    send("plan_select_reviewed", true);
    send("plan_approve_selected", true);
    for (auto kind : {"plan_prepare_node", "plan_repair_proof_read", "plan_repair_propose_reviewed"})
        send(kind, count == 24);
    for (auto kind : {"plan_repair_propose", "plan_select", "plan_selection_result", "plan_approval_result",
                      "plan_node_preparation_result", "plan_repair_proof_page", "plan_other"})
        send(kind, false);
    auto foreign = context;
    foreign.replace(foreign.find(s.host), s.host.size(), "another-host");
    for (auto kind : {"plan_selection_result", "plan_approval_result"}) {
        s.reply(link, R"({"type":")" + string(kind) + R"(","context":)" + context + "}");
        assert(received == vector<string>{kind});
        received.clear();
        s.reply(link, R"({"type":")" + string(kind) + R"("})");
        s.reply(link, R"({"type":")" + string(kind) + R"(","context":)" + foreign + "}");
        assert(received.empty());
    }
    for (auto kind : {"plan_node_preparation_result", "plan_repair_proof_page"}) {
        s.reply(link, R"({"type":")" + string(kind) + R"(","context":)" + context + "}");
        if (count == 24) {
            assert(received == vector<string>{kind});
            received.clear();
        } else
            assert(received.empty());
    }
    for (auto kind : {"plan_select", "plan_select_reviewed", "plan_approve_selected", "plan_prepare_node"})
        s.reply(link, R"({"type":")" + string(kind) + R"(","context":)" + context + "}");
    s.reply(link, R"({"type":"plan_proof_page","prepared_goal_checks":[]})");
    s.reply(link, R"({"type":"plan_proof_page","context":)" + foreign + R"(,"prepared_goal_checks":[]})");
    assert(received.empty());
    s.reply(link, R"({"type":"plan_proof_page","context":)" + context + R"(,"prepared_goal_checks":[]})");
    assert(received.size() == size_t(count == 24));
    received.clear();
    for (auto kind : {"workspace_context_begin", "dialogue_start_workspace", "plan_recovery_export"})
        send(kind, count >= 16);
    for (auto kind :
         {"plan_report_catalog", "plan_report_read", "plan_report_seal", "plan_report_retention_preview",
          "plan_retire_retaining_report", "plan_report_release_preview", "plan_report_release",
          "plan_report_recovery_export", "plan_report_recovery_cancel", "plan_report_recovery_claim"})
        send(kind, count >= 20);
    send("plan_report_procedure_review", false);
    send("plan_report_page", false);
    send("dialogue_start", true);
    s.reply(link, R"({"type":"plan_report_read","context":{}})");
    s.reply(link, R"({"type":"plan_report_result"})");
    assert(received.empty());
    for (auto kind :
         {"plan_report_catalog_page", "plan_report_page", "plan_report_result", "plan_report_change_result",
          "plan_report_retention_review", "plan_report_release_review", "plan_report_release_result",
          "retained_plan_report_released", "plan_report_recovery_offer", "plan_report_recovery_result"}) {
        s.reply(link, R"({"type":")" + string(kind) + R"(","context":{}})");
        if (count >= 20) {
            assert(received == vector<string>{kind});
            received.clear();
        } else
            assert(received.empty());
    }
    s.reply(link, R"({"type":"plan_result","status":"plan_retired"})");
    assert(received == vector<string>{"plan_result"});
    link.withdraw();
    assert(!link.reports_supported() && !link.plan_actions_supported());
    json_object_set_string_member(body, "type", "plan_select_reviewed");
    assert(!link.send_workspace(body));
}
void fallback() {
    Mock s;
    EvaLink link(s.path, "test-sid");
    link.enable_workspace([](JsonObject *) { assert(false); });
    for (auto count : {24, 20, 16, 10})
        reject(s, link, count);
    s.accept_host(link);
    assert(link.ready() && !link.workspace_ready() && !link.extended_workspace() &&
           !link.reports_supported() && !link.plan_actions_supported());
}

void strict_handshake() {
    Mock s;
    EvaLink link(s.path, "test-sid");
    link.enable_workspace([](JsonObject *) { assert(false); });
    auto wrong = features(24);
    string pair = R"("plan_prepared_goal_evidence_v1","plan_repair_evidence_v1")";
    wrong.replace(wrong.find(pair), pair.size(),
                  R"("plan_repair_evidence_v1","plan_prepared_goal_evidence_v1")");
    for (auto &bad : {host_accepted(wrong), host_accepted(features(20)),
                      string(R"({"type":"rejected","reason":"invalid_schema","unexpected":true})")}) {
        s.hello(link, true);
        s.reply(link, bad);
        assert(!link.workspace_ready() && !link.reports_supported() && !link.plan_actions_supported());
        s.drop();
        g_usleep(1050000);
    }
    admitted(s, link);
    // A rejection after identity acceptance is never a downgrade signal.
    s.reply(link, R"({"type":"rejected","reason":"invalid_schema"})");
    assert(!link.reports_supported() && !link.plan_actions_supported());
    s.drop();
    g_usleep(1050000);
    admitted(s, link);
}

void credentials() {
    Mock server;
    auto refused = [&](string path, string session) {
        EvaLink link(std::move(path), std::move(session));
        link.tick();
        assert(!link.ready() && !link.authorized());
        assert(accept(server.listener, nullptr, nullptr) < 0 && errno == EAGAIN);
        link.withdraw();
        assert(link.cleared_to_close());
    };
    refused(server.path, "");
    refused(server.path, "test session");
    assert(chmod(server.path.c_str(), 0666) == 0);
    refused(server.path, "test-sid");
    assert(chmod(server.path.c_str(), 0600) == 0);
    assert(chmod(server.dir.c_str(), 0755) == 0);
    refused(server.path, "test-sid");
    assert(chmod(server.dir.c_str(), 0700) == 0);
    auto alias = server.dir + "/alias";
    assert(symlink(server.path.c_str(), alias.c_str()) == 0);
    refused(alias, "test-sid");
    assert(unlink(alias.c_str()) == 0);
}

void negotiation() {
    Mock s;
    EvaLink link(s.path, "test-sid");
    EvaRect viewport{0, 0, 640, 480}, candidate{500, 60, 90, 120};
    link.geometry(viewport, {candidate}, {});
    link.focus(false);
    link.focus(true);
    link.input(false, false);
    link.recall(); // Never replay commands sent before admission.
    s.accept_host(link);
    g_autoptr(JsonObject) geometry = s.next("geometry");
    assert(json_array_get_length(json_object_get_array_member(geometry, "candidates")) == 1);
    assert(json_object_get_int_member(geometry, "revision") == 1);
    g_autoptr(JsonObject) focus = s.next("focus");
    assert(json_object_get_boolean_member(focus, "focused"));
    json_object_unref(s.next("input"));
    link.geometry(viewport, {candidate}, {});
    link.tick();
    s.quiet();
    link.geometry(viewport, {candidate}, vector<EvaRect>(65, candidate));
    link.tick();
    g_autoptr(JsonObject) empty = s.next("geometry");
    assert(!json_array_get_length(json_object_get_array_member(empty, "candidates")));
    link.geometry(viewport, {candidate}, {});
    link.presence("hidden");
    link.appearance("fox", "full");
    link.recall();
    link.tick();
    for (auto type : {"presence", "appearance", "geometry", "recall"})
        json_object_unref(s.next(type));
    assert(link.skin() == "cat" && link.motion() == "static");
    s.transmit(frame(R"({"type":"appearance","skin":"fox","motion":"full"})") +
               frame(R"({"type":"comfort","quiet":true,"night":false})"));
    link.tick();
    assert(link.skin() == "fox" && link.motion() == "calm");
    s.reply(link, R"({"type":"prepare","epoch":1})");
    g_autoptr(JsonObject) prepared = s.next("prepared");
    assert(json_object_get_int_member(prepared, "epoch") == 1);
    auto token = s.token();
    s.reply(link, "{\"type\":\"snapshot\",\"revision\":3,\"token\":" + token +
                      R"(,"mode":"follow_me","pose":"idle","recovery_blocked":false})");
    assert(!link.authorized());
    s.grant(link, s.token(1, "different"));
    s.grant(link, token, 2);
    assert(!link.authorized());
    s.grant(link, token);
    assert(link.authorized());
    s.reply(link, "{\"type\":\"snapshot\",\"revision\":4,\"token\":" + token +
                      R"(,"mode":"stay_here","pose":"look_at","recovery_blocked":false})");
    assert(link.mode() == "stay_here" && link.pose() == "look_at");
    auto key = link.key();
    link.presented("invalid");
    link.presented(key);
    link.presented(key);
    link.tick();
    json_object_unref(s.next("presented"));
    s.quiet();

    s.reply(link, "{\"type\":\"revoke\",\"token\":" + s.token(2) + "}");
    assert(link.authorized());
    link.withdraw();
    assert(!link.cleared_to_close() && !link.authorized());
    json_object_unref(s.next("withdraw"));
    s.reply(link, "{\"type\":\"revoke\",\"token\":" + token + "}");
    auto pending = link.pending_key();
    assert(link.retiring() && !pending.empty());
    s.reply(link, "{\"type\":\"retirement_accepted\",\"token\":" + token + "}");
    link.retired("stale", 4);
    link.retired(pending, 0);
    link.tick();
    s.quiet();
    assert(link.retiring() && !link.cleared_to_close());
    link.retired(pending, 5);
    link.retired(pending, 6);
    link.tick();
    g_autoptr(JsonObject) retired = s.next("retired");
    assert(json_object_get_int_member(retired, "presentation_serial") == 5);
    s.quiet();
    s.reply(link, "{\"type\":\"retirement_accepted\",\"token\":" + s.token(2) + "}");
    assert(link.retiring());
    s.reply(link, "{\"type\":\"retirement_accepted\",\"token\":" + token + "}");
    assert(!link.retiring() && !link.cleared_to_close());
    s.reply(link, R"({"type":"withdrawal_accepted","host_id":"other","incarnation":1})");
    assert(!link.cleared_to_close());
    s.reply(link, "{\"type\":\"withdrawal_accepted\",\"host_id\":\"" + s.host + "\",\"incarnation\":1}");
    assert(link.cleared_to_close());
}
void reconnect() {
    Mock s;
    EvaLink link(s.path, "test-sid");
    s.accept_host(link);
    auto old = s.token();
    s.grant(link, old);
    assert(link.authorized());
    auto old_key = link.key();
    s.drop();
    link.tick();
    assert(!link.ready() && !link.authorized() && link.retiring() && link.pending_key().empty());
    g_usleep(1010000);
    s.accept_host(link, "restarted");
    auto key = link.pending_key();
    assert(!key.empty() && key != old_key);
    link.retired(old_key, 7);
    s.grant(link, s.token());
    assert(!link.authorized());
    s.quiet();
    link.retired(key, 8);
    link.tick();
    g_autoptr(JsonObject) retired = s.next("retired");
    assert(value(json_object_get_object_member(retired, "token"), "boot_id") == "boot");
    s.reply(link, "{\"type\":\"retirement_accepted\",\"token\":" + old + "}");
    s.grant(link, old);
    assert(!link.authorized());
    s.grant(link, s.token(1));
    assert(link.authorized());
    s.reply(link, "{\"type\":\"revoke\",\"token\":" + s.token(1) + "}");
    link.retired(link.pending_key(), 9);
    link.tick();
    json_object_unref(s.next("retired"));
    s.reply(link, "{\"type\":\"retirement_accepted\",\"token\":" + s.token(1) + "}");
    s.grant(link, s.token(1), 5);
    assert(!link.authorized());
}
void invalid_handshakes() {
    for (
        auto wire :
        {frame(R"({"type":"accepted","boot_id":"b","session_id":"wrong","companion_id":"eva"})"),
         frame(
             R"({"type":"accepted","boot_id":"b","boot_id":"b","session_id":"test-sid","companion_id":"eva"})"),
         frame(R"({"type":"grant"})"), frame("{"), string("\0\1\0\1", 4)}) {
        Mock s;
        EvaLink link(s.path, "test-sid");
        s.hello(link);
        s.transmit(wire);
        link.tick();
        assert(!link.ready() && !link.authorized());
    }
}
} // namespace
int main() {
    credentials();
    workspace();
    clearance();
    queued_grant();
    stalled_retirement();
    for (auto count : {24, 20, 16, 10})
        report_workspace(count);
    strict_handshake();
    fallback();
    negotiation();
    reconnect();
    invalid_handshakes();
}
