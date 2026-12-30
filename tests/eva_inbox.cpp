#include "eva_inbox.hpp"
#include "eva_channel.hpp"
#include <cassert>
#include <iostream>
#include <string_view>

using namespace temper;
using namespace std;
namespace {
using Object = shared_ptr<JsonObject>;

Object parse(const string &s) {
    g_autoptr(JsonNode) n = json_from_string(s.c_str(), nullptr);
    assert(n && JSON_NODE_HOLDS_OBJECT(n));
    return Object(json_node_dup_object(n), json_object_unref);
}
JsonObject *child(JsonObject *o, const char *key) {
    return json_object_get_object_member(o, key);
}
string field(JsonObject *o, const char *key) {
    return json_object_get_string_member(o, key);
}
GtkWidget *button(GtkWidget *widget, string_view name) {
    if (GTK_IS_BUTTON(widget)) {
        auto *label = gtk_button_get_child(GTK_BUTTON(widget));
        if (label && GTK_IS_LABEL(label) && gtk_label_get_text(GTK_LABEL(label)) == name)
            return widget;
    }
    for (auto *c = gtk_widget_get_first_child(widget); c; c = gtk_widget_get_next_sibling(c))
        if (auto *w = button(c, name))
            return w;
    return nullptr;
}
string preview(GtkWidget *widget) {
    if (GTK_IS_TEXT_VIEW(widget)) {
        auto *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget));
        GtkTextIter a, b;
        gtk_text_buffer_get_bounds(buffer, &a, &b);
        g_autofree char *s = gtk_text_buffer_get_text(buffer, &a, &b, false);
        return s;
    }
    for (auto *c = gtk_widget_get_first_child(widget); c; c = gtk_widget_get_next_sibling(c))
        if (auto result = preview(c); !result.empty())
            return result;
    return {};
}
void await(function<bool()> done) {
    auto end = g_get_monotonic_time() + 5000000;
    while (!done() && g_get_monotonic_time() < end) {
        g_main_context_iteration(nullptr, false);
        g_usleep(1000);
    }
    assert(done());
}
struct Fixture {
    vector<Object> sent;
    shared_ptr<EvaChannel> channel;
    GtkWindow *parent = nullptr, *dialog = nullptr;
    explicit Fixture(string project = "work") {
        channel = make_shared<EvaChannel>(EvaContext{"local", "pane", std::move(project), 7},
                                          [this](JsonObject *msg) {
                                              sent.emplace_back(json_object_ref(msg), json_object_unref);
                                              return true;
                                          });
    }
    ~Fixture() {
        if (parent)
            gtk_window_destroy(parent);
    }
    void open() {
        if (!parent)
            parent = GTK_WINDOW(gtk_window_new());
        eva_inbox(parent, channel);
        eva_inbox(parent, channel);
        dialog = nullptr;
        auto *windows = gtk_window_get_toplevels();
        for (guint i = 0; i < g_list_model_get_n_items(windows); ++i) {
            g_autoptr(GtkWindow) w = GTK_WINDOW(g_list_model_get_item(windows, i));
            if (gtk_window_get_transient_for(w) == parent) {
                assert(!dialog);
                dialog = w;
            }
        }
        assert(dialog);
    }
    GtkWidget *get(string_view name) { return button(GTK_WIDGET(dialog), name); }
    void click(string_view name) {
        auto *w = get(name);
        assert(w);
        g_signal_emit_by_name(w, "clicked");
    }
    void shown(string_view name) {
        await([&] {
            auto *w = get(name);
            return w && gtk_widget_is_sensitive(w);
        });
    }
    void observe(const string &s, bool stale = false) {
        auto msg = parse(s);
        auto type = field(msg.get(), "type");
        auto *o = type == "cognition_notice"     ? child(msg.get(), "notice")
                  : type == "cognition_proposal" ? child(msg.get(), "proposal")
                  : type == "goals"              ? msg.get()
                                                 : nullptr;
        if (o) {
            auto *ctx = channel->context().encode();
            if (stale)
                json_object_set_int_member(ctx, "revision", 8);
            json_object_set_object_member(o, "context", ctx);
        }
        eva_inbox_observe(channel, msg.get());
        channel->receive(msg.get());
    }
    void notice(int id, bool stale = false, string text = "A report") {
        string n = to_string(id);
        observe(
            R"({"type":"cognition_notice","notice":{"notice_id":"notice-)" + n +
                R"(","task_ref":"task:job-)" + n + R"(","text":")" + text +
                R"(","mode":"report_status","explanation":"Job completed.","evidence_refs":["evt:task:job"],"offer":null}})",
            stale);
    }
    void proposal(string id, string scope = "work", bool stale = false, string digest = string(64, 'a')) {
        observe(
            R"({"type":"cognition_proposal","proposal":{"proposal_id":")" + id + R"(","digest":")" + digest +
                R"(","explanation":"Save this setting.","change":{"kind":"remember","scope":{"kind":"project","id":")" +
                scope +
                R"("},"key":"theme","value":"dark","memory_kind":"preference","source_refs":[],"supersedes":null}}})",
            stale);
    }
    void agent(string id, string title = "Build", bool stale = false) {
        observe(R"({"type":"cognition_proposal","proposal":{"proposal_id":")" + id + R"(","digest":")" +
                    string(64, 'e') +
                    R"(","explanation":"Use the local build.","change":{"kind":"agent_task","title":")" +
                    title + R"(","goal":"Compile\nthen check."}}})",
                stale);
    }
    JsonObject *last(string type) {
        assert(!sent.empty() && field(sent.back().get(), "type") == type);
        return sent.back().get();
    }
    size_t count() const { return eva_inbox_count(channel); }
};

void bounded() {
    Fixture f;
    f.notice(1, true);
    f.notice(1, false, string(2049, 'A'));
    f.notice(1, false, "\\u0007");
    f.proposal("bad", "elsewhere");
    f.proposal("bad", "work", true);
    f.proposal("bad", "work", false, string(64, 'G'));
    assert(!f.count());
    for (int i = 1; i <= 8; ++i) {
        f.notice(i);
        f.proposal("prop-" + to_string(i));
    }
    f.notice(8);
    assert(f.count() == 8 && f.sent.empty());
    Fixture second;
    assert(second.count() == 0);
    f.observe(R"({"type":"cognition_notice_revoked","notice_id":"notice-8"})");
    assert(f.count() == 7);
    f.observe(R"({"type":"cognition_notice_withdrawn","reason":"locked"})");
    assert(!f.count());
    f.notice(11);
    f.channel->invalidate();
    assert(!f.count());
}

void suggestions() {
    Fixture unassigned(""), a, b;
    unassigned.agent("work");
    assert(unassigned.count() == 1 && eva_suggestions(unassigned.channel).empty());
    a.agent("stale", "Build", true);
    a.agent("repair-fix");
    a.agent("plan-node-private");
    a.proposal("memory");
    assert(a.count() == 3 && eva_suggestions(a.channel).empty());
    a.agent("one");
    b.agent("one");
    auto task = eva_suggestions(a.channel).at(0);
    assert(task->id == "one" && task->digest == string(64, 'e') && task->title == "Build" &&
           task->goal == "Compile\nthen check." && task->explanation == "Use the local build.");
    auto copy = make_shared<const EvaSuggestion>(*task);
    assert(!eva_guard_suggestion({}, task) && !eva_guard_suggestion(a.channel, {}) &&
           !eva_guard_suggestion(a.channel, copy) && !eva_guard_suggestion(b.channel, task) &&
           !eva_consume_suggestion(a.channel, task));
    assert(eva_guard_suggestion(a.channel, task) && eva_guard_suggestion(a.channel, task));
    assert(!eva_consume_suggestion(b.channel, task) && !eva_consume_suggestion(a.channel, copy));
    // Neither duplicate broadcasts nor delayed unrelated results replace
    // the exact suggestion being reviewed.
    a.agent("one", "A different task");
    a.observe(R"({"type":"cognition_proposal_result","proposal_id":"one","status":"handoff_sent"})");
    a.observe(R"({"type":"plan_approval_result","proposal_id":"one","status":"handoff_sent"})");
    for (int i = 0; i < 8; ++i)
        a.agent("later-" + to_string(i));
    auto available = eva_suggestions(a.channel);
    assert(a.count() == 4 && available.size() == 4 && available.front() == task &&
           available.back()->id == "later-7");
    assert(eva_consume_suggestion(a.channel, task));
    assert(!eva_consume_suggestion(a.channel, task) && !eva_guard_suggestion(a.channel, task));
    // A failed transmit after local consumption must never restore approval.
    // Shift the ordinary retirement cache past its bound before replay.
    for (int i = 0; i < 40; ++i) {
        a.agent("used-" + to_string(i));
        auto next = eva_suggestions(a.channel).back();
        assert(eva_guard_suggestion(a.channel, next) && eva_consume_suggestion(a.channel, next));
    }
    a.agent("one");
    assert(a.count() == 3 && b.count() == 1 && a.sent.empty() && b.sent.empty());
    auto other = eva_suggestions(b.channel).front();
    assert(eva_guard_suggestion(b.channel, other));
    b.observe(R"({"type":"cognition_notice_withdrawn","reason":"locked"})");
    b.agent("one");
    assert(!b.count() && !eva_consume_suggestion(b.channel, other));
    b.agent("another");
    auto last = eva_suggestions(b.channel).front();
    assert(eva_guard_suggestion(b.channel, last));
    b.channel->invalidate();
    assert(eva_suggestions(b.channel).empty() && !eva_guard_suggestion(b.channel, last) &&
           !eva_consume_suggestion(b.channel, last));
}

void evictions() {
    Fixture f;
    f.agent("repeated");
    auto old = eva_suggestions(f.channel).front();
    for (int i = 0; i < 4; ++i)
        f.agent("other-" + to_string(i));
    f.agent("repeated");
    assert(eva_suggestions(f.channel).back() != old && !eva_guard_suggestion(f.channel, old));
    f.observe(R"({"type":"cognition_notice_withdrawn","reason":"locked"})");
    f.agent("oldest");
    auto first = eva_suggestions(f.channel).front();
    assert(eva_guard_suggestion(f.channel, first));
    for (int i = 0; i < 3; ++i) {
        f.agent("next-" + to_string(i));
        assert(eva_guard_suggestion(f.channel, eva_suggestions(f.channel).back()));
    }
    f.agent("fresh");
    assert(!eva_guard_suggestion(f.channel, first) && !eva_consume_suggestion(f.channel, first));
    auto rows = eva_suggestions(f.channel);
    f.agent("oldest");
    assert(rows.size() == 4 && rows.back()->id == "fresh" && rows == eva_suggestions(f.channel));
    f.observe(R"({"type":"cognition_proposal_result","proposal_id":"next-0","status":"proposal_stale"})");
    assert(f.count() == 3 && !eva_consume_suggestion(f.channel, rows.front()));
}

void guard_limit() {
    Fixture f;
    f.agent("bound");
    auto first = eva_suggestions(f.channel).front();
    assert(eva_guard_suggestion(f.channel, first));
    for (int i = 1; i < 1024; ++i) {
        f.agent("used-" + to_string(i));
        auto next = eva_suggestions(f.channel).back();
        assert(eva_guard_suggestion(f.channel, next) && eva_consume_suggestion(f.channel, next));
    }
    f.agent("new");
    auto newest = eva_suggestions(f.channel).back();
    assert(!eva_guard_suggestion(f.channel, newest) && !eva_consume_suggestion(f.channel, newest));
    assert(eva_guard_suggestion(f.channel, first) && eva_consume_suggestion(f.channel, first));
    f.agent("used-1");
    f.agent("bound");
    assert(f.count() == 1 && eva_suggestions(f.channel).front() == newest);
}

void guarded_actions() {
    Fixture f;
    const string approve = "Approve and open draft composer";
    f.agent("first");
    f.agent("other", "Other");
    auto first = eva_suggestions(f.channel).front();
    f.open();
    f.click("Agent task · Build");
    f.shown(approve);
    g_autoptr(GtkWidget) stale = GTK_WIDGET(g_object_ref(f.get(approve)));
    assert(eva_guard_suggestion(f.channel, first));
    f.shown("Decline");
    assert(!f.get(approve) && preview(GTK_WIDGET(f.dialog)).find("Project plans") != string::npos);
    g_signal_emit_by_name(stale, "clicked");
    assert(f.sent.empty());
    gtk_window_destroy(f.dialog);
    f.open();
    f.click("Agent task · Other");
    f.shown(approve);
    f.click(approve);
    assert(field(f.last("cognition_proposal_approve"), "proposal_id") == "other");
    f.observe(R"({"type":"cognition_proposal_result","proposal_id":"other","status":"handoff_sent"})");
    f.click("Agent task · Build");
    f.shown("Decline");
    assert(!f.get(approve) && eva_guard_suggestion(f.channel, first));
    f.click("Decline");
    auto *declined = f.last("cognition_proposal_decline");
    assert(field(declined, "proposal_id") == "first" && json_object_get_size(declined) == 2);
    assert(!eva_consume_suggestion(f.channel, first) && !f.count());
    f.observe(R"({"type":"cognition_proposal_result","proposal_id":"first","status":"declined"})");
    f.agent("first");
    assert(f.count() == 0);
    f.agent("final");
    auto final_task = eva_suggestions(f.channel).at(0);
    assert(eva_guard_suggestion(f.channel, final_task));
    f.click("Agent task · Build");
    f.shown("Decline");
    assert(eva_consume_suggestion(f.channel, final_task));
    assert(!f.get("Decline") && !f.count() && f.sent.size() == 2);
}

void notices() {
    Fixture f;
    f.notice(1);
    f.notice(2);
    f.open();
    assert(f.sent.empty());
    f.click("●  task:job-1");
    f.observe(R"({"type":"cognition_notice_revoked","notice_id":"notice-1"})");
    f.click("●  task:job-2");
    assert(f.sent.empty());
    f.shown("Dismiss notice");
    assert(f.sent.size() == 1 && f.count() == 0);
    assert(field(f.last("cognition_notice_displayed"), "notice_id") == "notice-2");
    gtk_window_destroy(f.dialog);
    f.open();
    f.click("task:job-2");
    f.shown("Dismiss notice");
    assert(f.sent.size() == 1);
    f.click("Dismiss notice");
    assert(field(f.last("cognition_notice_dismissed"), "notice_id") == "notice-2");
    assert(!f.get("task:job-2"));
}

void drafts() {
    const string action = "Approve and open draft composer";
    auto agent = [](string title) {
        return R"({"type":"cognition_proposal","proposal":{"proposal_id":"draft","digest":")" +
               string(64, 'd') + R"(","explanation":"Try a task","change":{"kind":"agent_task","title":")" +
               title + R"(","goal":"build project"}}})";
    };
    Fixture f;
    f.observe(agent("build"), true);
    f.observe(agent("multiline\\nname"));
    f.observe(agent("hidden\\u200bname"));
    f.observe(agent(string(257, 'X')));
    assert(!f.count());
    f.observe(agent("build"));
    f.open();
    f.click("Agent task · build");
    f.click(action);
    assert(f.sent.empty());
    f.shown(action);
    string text = preview(GTK_WIDGET(f.dialog));
    for (auto &s : vector<string>{"draft composer", "project work", "No task is created or run",
                                  "enter the local command", "build project", string(64, 'd')})
        assert(text.find(s) != string::npos);
    assert(f.sent.empty());
    f.click(action);
    auto *approval = f.last("cognition_proposal_approve");
    assert(f.sent.size() == 1 && json_object_get_size(approval) == 4 &&
           f.channel->context().matches(approval));
    assert(field(approval, "proposal_id") == "draft" && field(approval, "digest") == string(64, 'd'));
    assert(!f.count() && !f.get(action));
    f.observe(R"({"type":"cognition_proposal_result","proposal_id":"draft","status":"handoff_sent"})");
    assert(f.sent.size() == 1);
    f.observe(
        R"({"type":"cognition_proposal","proposal":{"proposal_id":"watch","digest":")" + string(64, 'c') +
        R"(","explanation":"Wait","change":{"kind":"watch_task","task_ref":"task:t","notify_on":["failed"],"expires_at_ms":123}}})");
    f.click("Watch · task:t");
    f.shown("Decline");
    assert(!f.get(action) && !f.get("Approve this memory") && f.sent.size() == 1);

    Fixture unassigned("");
    unassigned.observe(agent("build"));
    unassigned.open();
    unassigned.click("Agent task · build");
    unassigned.shown("Decline");
    assert(!unassigned.get(action) && !unassigned.get("Approve this memory") && unassigned.sent.empty());
}

void actions() {
    Fixture f;
    f.proposal("one");
    f.open();
    f.click("Memory · theme");
    f.click("Approve this memory");
    assert(f.sent.empty());
    f.shown("Approve this memory");
    f.click("Approve this memory");
    auto *approval = f.last("cognition_proposal_approve");
    assert(field(approval, "proposal_id") == "one" && field(approval, "digest") == string(64, 'a') &&
           f.channel->context().matches(approval));
    assert(!f.count() && !f.get("Approve this memory"));
    f.observe(R"({"type":"cognition_proposal_result","proposal_id":"one","status":"remembered"})");
    f.proposal("one");
    assert(!f.count());
    f.observe(
        R"({"type":"cognition_proposal","proposal":{"proposal_id":"agent","digest":")" + string(64, 'b') +
        R"(","explanation":"Try a task","change":{"kind":"agent_task","title":"build","goal":"build project"}}})");
    f.click("Agent task · build");
    f.shown("Decline");
    assert(!f.get("Approve this memory"));
    f.click("Decline");
    assert(field(f.last("cognition_proposal_decline"), "proposal_id") == "agent");
    f.click("Refresh goals");
    assert(f.channel->context().matches(f.last("goal_list")));
    string goals =
        R"({"type":"goals","goals":[{"goal_id":"g","task_ref":"task:build","notify_on":["succeeded","needs_review"],"expires_at_ms":123,"origin":"explicit"},{"goal_id":"invalid","task_ref":"task:bad","notify_on":["running"],"expires_at_ms":123,"origin":"explicit"}]})";
    f.observe(goals, true);
    assert(!f.get("task:build"));
    f.observe(goals);
    assert(!f.get("task:bad"));
    f.click("task:build");
    f.shown("Stop watching");
    f.click("Stop watching");
    assert(field(f.last("goal_cancel"), "goal_id") == "g");
    f.observe(R"({"type":"cognition_proposal_result","proposal_id":null,"status":"goal_cancelled"})");
    assert(!f.get("task:build"));
    f.channel->invalidate();
    assert(!f.count());
}
} // namespace
int main() {
    bounded();
    suggestions();
    evictions();
    guard_limit();
    if (!gtk_init_check()) {
        cout << "Use Xvfb for rendered Shared Eva inbox checks\n";
        return 0;
    }
    notices();
    actions();
    drafts();
    guarded_actions();
    cout << "Shared Eva inbox checks passed\n";
}
