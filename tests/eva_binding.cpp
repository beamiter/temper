#include "eva_plans.hpp"
#include <cassert>
#include <stdexcept>

using namespace std;
using namespace temper;

namespace {
using Object = shared_ptr<JsonObject>;
const string evidence(64, 'a'), suggestion(64, 'b');
Object message(const char *type, const char *json = "{}") {
    g_autoptr(JsonNode) n = json_from_string(json, nullptr);
    assert(n);
    auto o = Object(json_node_dup_object(n), json_object_unref);
    json_object_set_string_member(o.get(), "type", type);
    return o;
}
string field(JsonObject *body, const char *key) {
    return json_object_get_string_member(body, key);
}
template <typename F> void rejects(F action) {
    try {
        action();
        assert(false);
    } catch (const invalid_argument &) {
    }
}

struct Fixture {
    EvaContext ctx{"terminal", "one", "project", 3};
    vector<Object> sent;
    bool writable = true;
    shared_ptr<EvaChannel> channel;
    plans::Session session;

    explicit Fixture(bool modern = false)
        : channel(make_shared<EvaChannel>(
              ctx,
              [this](JsonObject *body) {
                  assert(ctx.matches(body));
                  sent.emplace_back(json_object_ref(body), json_object_unref);
                  return writable;
              },
              modern, modern, modern)),
          session(channel) {}
    Object scoped(const char *type, const char *text = "{}") {
        auto o = message(type, text);
        json_object_set_object_member(o.get(), "context", ctx.encode());
        return o;
    }
    void broadcast(Object o) {
        eva_inbox_observe(channel, o.get());
        channel->receive(o.get());
    }
    void agent(const string &id) {
        auto o = message(
            "cognition_proposal",
            R"({"proposal":{"explanation":"A failing check","change":{"kind":"agent_task","title":"Same title","goal":"测试\nComplete both steps."}}})");
        auto *p = json_object_get_object_member(o.get(), "proposal");
        json_object_set_object_member(p, "context", ctx.encode());
        json_object_set_string_member(p, "proposal_id", id.c_str());
        json_object_set_string_member(p, "digest", suggestion.c_str());
        broadcast(o);
    }
    void remove(const string &id) {
        auto o = message("cognition_proposal_result", R"({"status":"declined"})");
        json_object_set_string_member(o.get(), "proposal_id", id.c_str());
        broadcast(o);
    }
    Object catalog() {
        auto o = scoped(
            "plan_catalog",
            R"({"plans":[{"plan_id":"plan","label":"Inspect","state":"unstarted","node_count":2,"retirable":false,"counts":{"ready":1,"blocked":1,"in_flight":0,"completed":0,"failed":0,"cancelled":0,"unknown":0}}]})");
        auto *row = json_array_get_object_element(json_object_get_array_member(o.get(), "plans"), 0);
        json_object_set_object_member(row, "origin", ctx.encode());
        return o;
    }
    Object nodes(bool page) {
        auto o = scoped(
            page ? (channel->plan_actions() ? "plan_repair_proof_page" : "plan_proof_page") : "plan_view",
            R"({"plan_id":"plan","nodes":[{"node_id":"check","state":"ready","operation_id":null},{"node_id":"finish","state":"blocked","operation_id":null}]})");
        if (page) {
            json_object_set_int_member(o.get(), "offset", 0);
            json_object_set_null_member(o.get(), "next_offset");
            json_object_set_string_member(o.get(), "digest", evidence.c_str());
            if (channel->plan_actions()) {
                json_object_set_string_member(o.get(), "repair_snapshot", string(64, 'c').c_str());
                for (auto key : {"prepared_goal_checks", "repair_failures"})
                    json_object_set_array_member(o.get(), key, json_array_new());
            }
        } else {
            plans::Graph graph{{"check", "testing", "Check the dependencies", {}},
                               {"finish", "review", "Review", {"check"}}};
            json_object_set_string_member(o.get(), "plan_json", plans::encode(graph).c_str());
            json_object_set_string_member(o.get(), "evidence_digest", evidence.c_str());
        }
        return o;
    }
    void review() {
        session.refresh();
        assert(session.observe(catalog().get()));
        session.review("plan");
        assert(session.observe(nodes(false).get()) && session.ready_nodes().empty());
        assert(session.observe(nodes(true).get()) && session.ready_nodes() == vector<string>{"check"});
    }
    JsonObject *last(const string &type) {
        assert(!sent.empty() && field(sent.back().get(), "type") == type);
        return sent.back().get();
    }
    Object receipt() {
        auto *request = last("plan_select_reviewed");
        assert(json_object_get_size(request) == 8 && field(request, "proposal_digest") == suggestion &&
               field(request, "evidence_digest") == evidence && field(request, "node_id") == "check" &&
               field(request, "plan_id") == "plan" &&
               g_uuid_string_is_valid(field(request, "request_id").c_str()));
        auto o =
            scoped("plan_selection_result", R"({"status":"plan_node_selected","selection_id":"chosen"})");
        for (auto key :
             {"request_id", "proposal_id", "proposal_digest", "plan_id", "node_id", "evidence_digest"})
            json_object_set_string_member(o.get(), key, field(request, key).c_str());
        return o;
    }
};

void protocol() {
    for (bool modern : {false, true}) {
        Fixture f(modern), other(modern);
        auto &s = f.session;
        f.agent("task1");
        f.agent("task2");
        other.agent("task1");
        auto items = eva_suggestions(f.channel);
        assert(items.size() == 2);
        rejects([&] { s.bind_suggestion("check", items[0]); });
        f.review();
        rejects([&] { s.bind_suggestion("finish", items[0]); });
        rejects([&] { s.bind_suggestion("check", eva_suggestions(other.channel)[0]); });
        rejects([&] { s.bind_suggestion("check", make_shared<EvaSuggestion>(*items[0])); });
        s.bind_suggestion("check", items[0]);
        auto stale = f.receipt();
        json_object_set_string_member(stale.get(), "request_id", "another");
        assert(!s.observe(stale.get()) && s.busy());
        stale = f.receipt();
        json_object_set_int_member(json_object_get_object_member(stale.get(), "context"), "revision", 4);
        assert(!s.observe(stale.get()) && s.busy());
        auto first = f.receipt();
        assert(s.observe(first.get()) && s.draft().suggestion == items[0] && !s.busy());
        rejects([&] { s.prepare("check"); });
        rejects([&] { s.bind_suggestion("check", items[1]); });
        auto before = f.sent.size();
        s.forget_draft();
        assert(f.sent.size() == before && eva_suggestions(f.channel) == items);
        rejects([&] { s.approve("chosen"); });
        s.bind_suggestion("check", items[1]);
        assert(!s.observe(first.get()) && s.busy());
        assert(s.observe(f.receipt().get()) && s.draft().suggestion == items[1]);
        rejects([&] { s.approve("other"); });
        s.approve(s.draft().selection);
        auto *request = f.last("plan_approve_selected");
        assert(json_object_get_size(request) == 3 && field(request, "selection_id") == "chosen");
        rejects([&] { s.approve("chosen"); });
        assert(eva_suggestions(f.channel) == vector<EvaSuggestionPtr>{items[0]});
        auto ack = f.scoped("plan_approval_result",
                            R"({"selection_id":"chosen","proposal_id":"task2","status":"handoff_sent"})");
        assert(s.observe(ack.get()) && !s.observe(ack.get()) && !s.loaded());
        assert(s.status().find("Handoff sent") != string::npos && f.sent.size() == before + 2);
        assert(eva_suggestions(other.channel).size() == 1);
    }
}

void invalidation() {
    for (auto key :
         {"proposal_id", "proposal_digest", "plan_id", "node_id", "evidence_digest", "selection_id"}) {
        Fixture f;
        f.review();
        f.agent("task");
        f.session.bind_suggestion("check", eva_suggestions(f.channel).front());
        auto reply = f.receipt();
        json_object_set_string_member(reply.get(), key, "");
        assert(f.session.observe(reply.get()) && !f.session.loaded() && f.session.draft().selection.empty());
        assert(!f.session.observe(f.receipt().get()));
        rejects([&] { f.session.approve("chosen"); });
    }
    Fixture f;
    f.agent("task");
    f.review();
    auto item = eva_suggestions(f.channel).front();
    f.session.bind_suggestion("check", item);
    auto denied = f.receipt();
    json_object_set_null_member(denied.get(), "selection_id");
    json_object_set_string_member(denied.get(), "status", "plan_evidence_stale");
    assert(f.session.observe(denied.get()) && !f.session.loaded());
    f.review();
    f.session.bind_suggestion("check", item);
    auto late = f.receipt();
    f.remove("task");
    assert(f.session.tick() && !f.session.observe(late.get()));
    f.review();
    f.agent("new");
    f.session.bind_suggestion("check", eva_suggestions(f.channel).front());
    assert(f.session.observe(f.receipt().get()));
    f.remove("new");
    rejects([&] { f.session.approve("chosen"); });
    assert(f.session.tick() && f.session.draft().selection.empty());
    f.review();
    f.agent("lost");
    f.session.bind_suggestion("check", eva_suggestions(f.channel).front());
    assert(f.session.observe(f.receipt().get()));
    f.writable = false;
    f.session.approve("chosen");
    assert(!f.session.loaded() && eva_suggestions(f.channel).empty());
    f.agent("lost");
    assert(eva_suggestions(f.channel).empty());
}

GtkWindow *child(GtkWindow *parent) {
    auto *list = gtk_window_get_toplevels();
    for (guint i = 0; i < g_list_model_get_n_items(list); ++i) {
        g_autoptr(GtkWindow) top = GTK_WINDOW(g_list_model_get_item(list, i));
        if (gtk_window_get_transient_for(top) == parent)
            return top;
    }
    return nullptr;
}
GtkWidget *find(GtkWidget *root, const string &name) {
    if ((GTK_IS_BUTTON(root) && g_strcmp0(gtk_button_get_label(GTK_BUTTON(root)), name.c_str()) == 0) ||
        gtk_widget_get_name(root) == name || (GTK_IS_TEXT_VIEW(root) && name == "preview"))
        return root;
    for (auto *w = gtk_widget_get_first_child(root); w; w = gtk_widget_get_next_sibling(w))
        if (auto *item = find(w, name))
            return item;
    return nullptr;
}
GtkWidget *widget(GtkWindow *dialog, const string &name) {
    auto *w = find(GTK_WIDGET(dialog), name);
    assert(w && gtk_widget_get_visible(w));
    return w;
}
void click(GtkWindow *dialog, const string &name) {
    auto *w = widget(dialog, name);
    assert(gtk_widget_is_sensitive(w));
    g_signal_emit_by_name(w, "clicked");
}
string content(GtkWindow *dialog) {
    auto *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget(dialog, "preview")));
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    g_autofree char *s = gtk_text_buffer_get_text(buffer, &start, &end, false);
    return s;
}

void gui(bool modern) {
    Fixture f(modern);
    auto *parent = GTK_WINDOW(gtk_window_new());
    auto open = [&] {
        eva_plans(parent, f.channel);
        auto *w = child(parent);
        f.broadcast(f.catalog());
        click(w, "Review");
        f.broadcast(f.nodes(false));
        f.broadcast(f.nodes(true));
        return w;
    };
    auto *panel = open();
    assert(!gtk_widget_get_visible(find(GTK_WIDGET(panel), "Bind suggestion…")));
    f.agent("first");
    f.agent("later");
    auto size = f.sent.size();
    click(panel, "Bind suggestion…");
    auto *dialog = child(panel);
    auto *nodes = GTK_DROP_DOWN(widget(dialog, "temper-bind-node"));
    auto *items = GTK_DROP_DOWN(widget(dialog, "temper-bind-suggestion"));
    auto *bind = widget(dialog, "Bind suggestion");
    assert(!gtk_widget_is_sensitive(bind));
    assert(gtk_drop_down_get_selected(nodes) == 0 && gtk_drop_down_get_selected(items) == 0);
    assert(g_list_model_get_n_items(gtk_drop_down_get_model(nodes)) == 2);
    gtk_drop_down_set_selected(items, 2);
    assert(!gtk_widget_is_sensitive(bind));
    gtk_drop_down_set_selected(nodes, 1);
    assert(gtk_widget_is_sensitive(bind));
    assert(content(dialog).find("测试\nComplete both steps.") != string::npos &&
           content(dialog).find("Check the dependencies") != string::npos &&
           content(dialog).find("A failing check") != string::npos);
    f.remove("first");
    assert(gtk_drop_down_get_selected(items) == 1 && content(dialog).find("later") != string::npos);
    f.agent("third");
    f.remove("later");
    assert(!gtk_widget_is_sensitive(bind) && !gtk_drop_down_get_selected(items));
    g_signal_emit_by_name(bind, "clicked");
    assert(f.sent.size() == size);
    click(dialog, "Cancel");
    assert(f.sent.size() == size && !child(panel));

    auto select = [&] {
        click(panel, "Bind suggestion…");
        auto *chooser = child(panel);
        for (auto *name : {"temper-bind-node", "temper-bind-suggestion"})
            gtk_drop_down_set_selected(GTK_DROP_DOWN(widget(chooser, name)), 1);
        click(chooser, "Bind suggestion");
        assert(!child(panel));
        return f.receipt();
    };
    auto old = select();
    gtk_window_destroy(panel);
    panel = open();
    auto valid = select();
    f.broadcast(old);
    assert(!find(GTK_WIDGET(panel), "Review suggestion…"));
    f.broadcast(valid);
    click(panel, "Review suggestion…");
    dialog = child(panel);
    assert(content(dialog).find("third") != string::npos);
    size = f.sent.size();
    click(dialog, "Cancel");
    assert(size == f.sent.size());
    click(panel, "Review suggestion…");
    f.remove("third");
    assert(!child(panel) && size == f.sent.size());
    gtk_window_destroy(panel);

    f.agent("once");
    panel = open();
    f.broadcast(select());
    click(panel, "Review suggestion…");
    size = f.sent.size();
    click(child(panel), "Approve handoff");
    assert(size + 1 == f.sent.size() && eva_suggestions(f.channel).empty());
    assert(field(f.last("plan_approve_selected"), "selection_id") == "chosen");
    f.channel->invalidate();
    assert(!child(parent));
    gtk_window_destroy(parent);
}
} // namespace
int main() {
    protocol();
    invalidation();
    if (gtk_init_check()) {
        gui(false);
        gui(true);
    }
}
