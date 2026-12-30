// Private, in-memory protocol fixtures. No sockets or credentials.
#include "eva_conversation.hpp"
#include <cassert>

using namespace std;
using namespace temper;
using eva_dialogue_detail::Conversation;
namespace {
const EvaContext ctx{"host", "pane", "project", 7, "task"};
const string first(32, 'a'), second(32, 'b'), code(32, 'f');
using Object = shared_ptr<JsonObject>;
string field(JsonObject *o, const char *key) {
    return json_object_get_string_member(o, key);
}
Object reply(const char *type, const EvaContext &context = ctx) {
    auto o = Object(json_object_new(), json_object_unref);
    json_object_set_string_member(o.get(), "type", type);
    json_object_set_object_member(o.get(), "context", context.encode());
    return o;
}
Object control(bool paused, const string &id = first) {
    auto o = reply("conversation_context");
    json_object_set_string_member(o.get(), "conversation_id", id.c_str());
    json_object_set_boolean_member(o.get(), "paused", paused);
    json_object_set_null_member(o.get(), "selection_expires_in_ms");
    json_object_set_null_member(o.get(), "turn_id");
    json_object_set_array_member(o.get(), "used_turn_ids", json_array_new());
    return o;
}
Object transfer(const char *status, const string &value = {}) {
    auto o = reply("conversation_transfer");
    json_object_set_string_member(o.get(), "status", status);
    if (value.empty())
        json_object_set_null_member(o.get(), "code");
    else
        json_object_set_string_member(o.get(), "code", value.c_str());
    return o;
}
Object sources(size_t n = 1, size_t bytes = 12) {
    auto o = control(false);
    json_object_set_string_member(o.get(), "turn_id", "current");
    auto *items = json_array_new();
    for (size_t i = 0; i < n; ++i) {
        auto id = "prior-" + to_string(i);
        json_array_add_string_element(json_object_get_array_member(o.get(), "used_turn_ids"), id.c_str());
        auto *entry = json_object_new();
        json_object_set_string_member(entry, "turn_id", id.c_str());
        json_object_set_string_member(entry, "user", string(bytes, 'Q').c_str());
        json_object_set_string_member(entry, "assistant", "response");
        json_array_add_object_element(items, entry);
    }
    json_object_set_array_member(o.get(), "used_turns", items);
    return o;
}
struct Fixture {
    vector<Object> sent;
    shared_ptr<EvaChannel> channel;
    Conversation c;
    explicit Fixture(EvaContext context = ctx, bool extended = true)
        : channel(make_shared<EvaChannel>(
              context,
              [&](JsonObject *o) {
                  assert(channel->context().matches(o));
                  sent.emplace_back(json_object_ref(o), json_object_unref);
                  return true;
              },
              extended)),
          c(channel) {}
    void receive(const Object &o, const string &turn = {}) {
        eva_conversation_observe(channel, o.get());
        c.observe(o.get(), turn);
    }
    void last(const string &type, const string &value = {}) {
        auto *request = sent.back().get();
        assert(field(request, "type") == type && json_object_get_size(request) == (value.empty() ? 2u : 3u));
        if (!value.empty())
            assert(field(request, type == "conversation_control" ? "action" : "code") == value);
    }
    void open() {
        c.open();
        last("conversation_control", "pause");
        assert(c.busy() && !c.ready());
        receive(control(true));
        assert(c.ready() && c.paused());
    }
    void claim_move() {
        open();
        c.claim(code);
        receive(transfer("imported"));
        assert(!c.history_available() && !c.load_history());
        receive(control(false, second));
        assert(!c.history_available() && !c.load_history());
        receive(control(true, second));
        assert(c.ready() && c.paused() && sent.size() == 3);
    }
};

Object page(Fixture &f, unsigned start, unsigned count = 1, bool more = false) {
    auto *request = f.sent.back().get();
    assert(field(request, "type") == "dialogue_history" && field(request, "scope") == "context");
    assert(json_object_get_size(request) == 5);
    auto o = reply("dialogue_history");
    json_object_set_int_member(o.get(), "request_id", json_object_get_int_member(request, "request_id"));
    json_object_set_string_member(o.get(), "scope", "context");
    json_object_set_string_member(o.get(), "status", "ok");
    auto *items = json_array_new();
    json_object_set_array_member(o.get(), "entries", items);
    auto token = [](unsigned n) { return string(64 - to_string(n).size(), '0') + to_string(n); };
    for (unsigned i = start; i < start + count; ++i) {
        g_autoptr(JsonNode) n = json_from_string(
            R"({"created_at_ms":120000,"route":"text","text":"shown","input":"question","reply":"answer",
            "generated":true,"displayed":false,"interrupted":false,"finished":true,"end":"response_complete",
            "recovered_after_restart":false,"generated_samples":null,"confirmed_played_samples":null,
            "receipts":null})",
            nullptr);
        auto *item = json_node_dup_object(n);
        auto origin = ctx;
        origin.host_id = "source-host";
        origin.pane_id = "source-pane";
        origin.revision = 2;
        json_object_set_object_member(item, "source", origin.encode());
        json_object_set_string_member(item, "turn_id", ("turn-" + to_string(i)).c_str());
        json_object_set_string_member(item, "input", ("question-" + to_string(i)).c_str());
        json_object_set_string_member(item, "cursor", token(i).c_str());
        json_array_add_object_element(items, item);
    }
    if (more)
        json_object_set_string_member(o.get(), "next_before", token(1000 + start).c_str());
    else
        json_object_set_null_member(o.get(), "next_before");
    return o;
}
JsonObject *item(const Object &p, unsigned index = 0) {
    return json_array_get_object_element(json_object_get_array_member(p.get(), "entries"), index);
}

void history_pages() {
    Fixture old(ctx, false);
    old.claim_move();
    assert(!old.c.history_available() && !old.c.load_history());
    Fixture f;
    auto &c = f.c;
    f.claim_move();
    assert(c.history_available() && c.history_text().empty() && !c.load_history(true));
    assert(c.load_history() && c.history_loading() && !c.load_history());
    assert(JSON_NODE_HOLDS_NULL(json_object_get_member(f.sent.back().get(), "before")));
    auto first_page = page(f, 1, 2, true);
    // Both ordinary local entries and a completed pair from its original pane.
    json_object_set_object_member(item(first_page, 1), "source", ctx.encode());
    json_object_set_string_member(item(first_page, 1), "route", "offline");
    auto wrong = page(f, 1);
    auto id = json_object_get_int_member(wrong.get(), "request_id");
    json_object_set_int_member(wrong.get(), "request_id", 1);
    f.receive(wrong);
    json_object_set_int_member(wrong.get(), "request_id", id);
    json_object_set_string_member(wrong.get(), "scope", "project");
    f.receive(wrong);
    json_object_set_string_member(wrong.get(), "scope", "context");
    json_object_set_int_member(json_object_get_object_member(wrong.get(), "context"), "revision", 8);
    f.receive(wrong);
    assert(c.history_loading() && c.history_text().empty());
    f.receive(first_page);
    assert(!c.history_loading() && c.history_older() && c.paused() && f.sent.size() == 4);
    assert(c.history_text().find("source-host") != string::npos);
    assert(c.history_text().find("question-1") < c.history_text().find("question-2"));
    assert(c.history_text().find("Offline") != string::npos);
    assert(c.load_history(true));
    assert(field(f.sent.back().get(), "before") == field(first_page.get(), "next_before"));
    f.receive(first_page);
    assert(c.history_loading());
    f.receive(page(f, 3));
    assert(!c.history_older() && c.history_text().find("question-3") != string::npos);
    for (unsigned i = 0; i < 4; ++i) {
        assert(c.load_history(i > 0));
        f.receive(page(f, 1 + 8 * i, 8, true));
    }
    assert(!c.history_older() && !c.load_history(true) &&
           c.history_text().find("question-32") != string::npos);
    assert(c.load_history());
    f.receive(page(f, 1, 0));
    assert(!c.history_loading() && c.history_text().empty() && !c.history_older());
}

void history_rejections() {
    Fixture f;
    f.claim_move();
    auto reject = [&](auto alter) {
        assert(f.c.load_history());
        auto p = page(f, 1, 2, true);
        alter(item(p, 1));
        f.receive(p);
        assert(f.c.history_text().empty() && !f.c.history_loading() && !f.c.history_older());
    };
    for (auto *name : {"project_id", "task_id"})
        reject([&](auto *e) {
            json_object_set_string_member(json_object_get_object_member(e, "source"), name, "wrong");
        });
    for (auto *name : {"finished", "generated"})
        reject([&](auto *e) { json_object_set_boolean_member(e, name, false); });
    for (auto *name : {"interrupted", "recovered_after_restart"})
        reject([&](auto *e) { json_object_set_boolean_member(e, name, true); });
    for (auto *name : {"input", "reply", "source", "cursor"})
        reject([&](auto *e) { json_object_set_null_member(e, name); });
    reject([](auto *e) { json_object_set_string_member(e, "route", "offline"); });
    reject([](auto *e) { json_object_set_string_member(e, "text", "withheld_outside_origin"); });
    reject([](auto *e) { json_object_set_string_member(e, "input", string(8193, 'x').c_str()); });
    assert(f.c.load_history());
    f.receive(page(f, 1, 9));
    assert(f.c.history_text().empty());
    assert(f.c.load_history());
    auto large = page(f, 1, 8);
    for (unsigned i = 0; i < 8; ++i)
        json_object_set_string_member(item(large, i), "input", string(6500, 'x').c_str());
    f.receive(large);
    assert(f.c.history_text().empty());
    assert(f.c.load_history());
    f.receive(page(f, 1, 1, true));
    assert(f.c.load_history(true));
    f.receive(page(f, 1));
    assert(f.c.history_text().empty() && !f.c.history_older());
    assert(f.c.load_history());
    auto stale = page(f, 1);
    json_object_set_string_member(stale.get(), "status", "history_cursor_stale");
    f.receive(stale);
    assert(!f.c.history_loading() && f.c.history_text().empty());
}

void history_grants() {
    Fixture f;
    auto &c = f.c;
    f.open();
    f.receive(transfer("imported"));
    assert(!c.history_available() && !c.load_history());
    c.close();
    f.sent.clear();
    f.claim_move();
    assert(c.load_history());
    f.receive(page(f, 1, 1, true));
    assert(c.load_history(true));
    auto late = page(f, 2);
    f.receive(reply("dialogue_history_withdrawn"));
    assert(!c.history_available() && c.history_text().empty() && !c.history_loading());
    c.close();
    Conversation reopened(f.channel);
    reopened.open();
    reopened.observe(control(true, second).get());
    assert(reopened.history_available() && reopened.history_text().empty() && reopened.load_history());
    reopened.observe(late.get());
    assert(reopened.history_loading() && reopened.history_text().empty());
    reopened.observe(page(f, 1, 1, true).get());
    assert(reopened.history_older() && reopened.load_history(true));
    auto after_reset = page(f, 2);
    reopened.reset();
    assert(!reopened.history_available() && reopened.history_text().empty());
    reopened.observe(after_reset.get());
    reopened.observe(control(true).get());
    assert(reopened.ready() && !reopened.history_available() && !reopened.load_history());
    reopened.close();
    Fixture g;
    g.claim_move();
    g.c.close();
    g.open();
    assert(!g.c.history_available());
    Fixture moved;
    moved.claim_move();
    moved.c.offer();
    moved.receive(transfer("exported", code));
    moved.receive(transfer("moved"));
    moved.receive(control(true));
    assert(!moved.c.history_available() && moved.c.ready());
}

void history_widget() {
    if (!gtk_init_check())
        return;
    Fixture f;
    g_autoptr(GtkWidget) root = GTK_WIDGET(g_object_ref_sink(f.c.history_widget()));
    assert(!gtk_widget_get_visible(root));
    f.claim_move();
    assert(gtk_widget_get_visible(root));
    auto *scroll = gtk_widget_get_prev_sibling(gtk_widget_get_last_child(root));
    auto *view = GTK_TEXT_VIEW(gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(scroll)));
    auto *buffer = gtk_text_view_get_buffer(view);
    assert(!gtk_text_view_get_editable(view) && !gtk_text_buffer_get_char_count(buffer));
    auto *tools = gtk_widget_get_prev_sibling(scroll);
    auto *load = gtk_widget_get_first_child(tools);
    auto *older = gtk_widget_get_next_sibling(load);
    auto *hide = gtk_widget_get_next_sibling(older);
    assert(gtk_widget_get_sensitive(load) && !gtk_widget_get_sensitive(older));
    g_signal_emit_by_name(load, "clicked");
    assert(f.c.history_loading() && !gtk_widget_get_sensitive(load));
    f.receive(page(f, 1, 1, true));
    assert(gtk_widget_get_sensitive(older) && gtk_text_buffer_get_char_count(buffer) > 0);
    g_signal_emit_by_name(older, "clicked");
    auto late = page(f, 2);
    g_signal_emit_by_name(hide, "clicked");
    f.receive(late);
    assert(!gtk_text_buffer_get_char_count(buffer) && !gtk_text_buffer_get_can_undo(buffer));
    g_signal_emit_by_name(load, "clicked");
    f.receive(page(f, 1));
    assert(gtk_text_buffer_get_char_count(buffer) > 0);
    f.receive(reply("dialogue_history_withdrawn"));
    assert(!gtk_widget_get_visible(root) && !gtk_text_buffer_get_char_count(buffer));
    f.c.close();
}
void controls() {
    Fixture f;
    auto &c = f.c;
    c.open();
    c.open();
    c.resume();
    c.reset();
    c.offer();
    c.claim(code);
    assert(f.sent.size() == 1);
    auto wrong = control(true);
    json_object_set_int_member(json_object_get_object_member(wrong.get(), "context"), "revision", 8);
    f.receive(wrong);
    f.receive(control(false));
    f.receive(sources());
    f.receive(control(true, ""));
    auto grant = control(true);
    json_object_set_int_member(grant.get(), "selection_expires_in_ms", 1000);
    f.receive(grant);
    assert(c.busy() && !c.ready());
    f.receive(control(true));
    assert(c.ready() && c.paused());
    c.resume();
    f.last("conversation_control", "resume");
    f.receive(control(false, second));
    assert(!c.ready());
    f.receive(control(false));
    assert(c.ready() && !c.paused());
    f.receive(sources(), "late");
    f.receive(sources(7), "current");
    f.receive(sources(1, 8192), "current");
    auto swapped = sources(2);
    auto *items = json_object_get_array_member(swapped.get(), "used_turns");
    json_object_set_string_member(json_array_get_object_element(items, 0), "turn_id", "prior-1");
    f.receive(swapped, "current");
    auto old = sources();
    json_object_set_string_member(old.get(), "conversation_id", second.c_str());
    f.receive(old, "current");
    assert(c.sources().empty());
    f.receive(sources(6), "current");
    assert(c.count() == 6 && c.sources().find("response") != string::npos);
    f.receive(sources(), "current");
    assert(c.count() == 6);
    c.pause();
    f.last("conversation_control", "pause");
    assert(c.sources().empty() && !c.ready());
    f.receive(control(true));
    c.reset();
    f.last("conversation_control", "clear");
    f.receive(control(true));
    assert(!c.ready());
    f.receive(control(true, second));
    assert(c.ready() && c.paused());
    c.close();
    assert(!c.ready() && c.sources().empty());
}
void moves() {
    Fixture f;
    auto &c = f.c;
    f.open();
    for (auto invalid : {string(31, 'a'), string(32, 'F'), string(33, '0'), string(32, ' ')})
        c.claim(invalid);
    assert(f.sent.size() == 1);
    c.offer();
    c.offer();
    f.last("conversation_transfer_export");
    f.receive(transfer("imported"));
    f.receive(transfer("exported", "unsafe"));
    assert(c.code().empty() && c.busy());
    f.receive(transfer("exported", code));
    assert(!c.busy() && c.code() == code && !c.ready());
    c.revoke();
    f.last("conversation_transfer_revoke");
    f.receive(transfer("revoked"));
    assert(c.ready() && c.code().empty());
    c.claim(code);
    f.last("conversation_transfer_import", code);
    f.receive(transfer("transfer_destination_has_history"));
    assert(c.ready());
    c.claim(code);
    f.receive(transfer("imported"));
    assert(!c.ready());
    f.receive(control(false, second));
    f.last("conversation_control", "pause");
    assert(!c.ready());
    f.receive(control(true, first));
    assert(!c.ready());
    f.receive(control(true, second));
    assert(c.ready() && c.paused());
    c.offer();
    f.receive(transfer("exported", code));
    f.receive(transfer("moved"));
    assert(!c.ready() && c.code().empty());
    f.last("conversation_control", "pause");
    f.receive(control(true, first));
    assert(c.ready() && c.paused());
    c.offer();
    f.receive(transfer("exported", code));
    c.close();
    f.last("conversation_transfer_revoke");
    assert(!c.ready() && c.code().empty());
    f.receive(transfer("revoked"));
    f.open();
    auto empty = ctx;
    empty.project_id.clear();
    Fixture unscoped(empty);
    unscoped.c.open();
    auto answer = control(true);
    json_object_set_object_member(answer.get(), "context", empty.encode());
    unscoped.receive(answer);
    assert(unscoped.c.ready());
    unscoped.c.offer();
    unscoped.c.claim(code);
    assert(unscoped.sent.size() == 1);
}
void stale() {
    Fixture f;
    f.c.open();
    f.c.close();
    f.c.open();
    assert(!f.c.ready() && f.sent.size() == 1);
    f.receive(control(true));
    assert(!f.c.ready() && f.sent.size() == 2);
    f.receive(control(true));
    assert(f.c.ready());
    f.c.claim(code);
    f.c.close();
    f.receive(transfer("imported"));
    f.c.open();
    assert(!f.c.ready() && f.sent.size() == 3);
    f.receive(control(true, second));
    assert(!f.c.ready() && f.sent.size() == 4);
    f.receive(control(true, second));
    assert(f.c.ready());
    f.c.offer();
    f.c.close();
    f.last("conversation_transfer_revoke");
    f.c.open();
    f.receive(transfer("exported", code));
    assert(!f.c.ready() && f.c.code().empty());
    f.receive(transfer("revoked"));
    f.last("conversation_control", "pause");
    assert(!f.c.ready());
    f.receive(control(true));
    assert(f.c.ready());
    f.c.resume();
    f.receive(control(false));
    f.receive(sources(), "current");
    assert(f.c.count() == 1);
    f.c.pause();
    f.receive(reply("dialogue_history_withdrawn"));
    auto sent = f.sent.size();
    f.receive(control(true));
    f.c.resume();
    assert(f.sent.size() == sent);
    assert(!f.c.ready() && !f.c.count() && f.c.sources().empty());
    f.channel->invalidate();
    f.c.close();
    assert(!f.c.ready());
}
} // namespace
int main() {
    controls();
    moves();
    stale();
    history_pages();
    history_rejections();
    history_grants();
    history_widget();
}
