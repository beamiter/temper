// In-memory messages only. No companion process, network or terminal.
#include "eva_dialogue.hpp"
#include <cassert>
#include <cstring>

using namespace std;
using namespace temper;
using eva_dialogue_detail::Dialogue;
using Change = Dialogue::Change;
namespace {
const EvaContext context{"host", "pane", "project", 7};
string value(JsonObject *body, const char *key) {
    return json_object_get_string_member(body, key);
}
struct Sink {
    JsonObject *last{};
    int sent{};
    bool take(JsonObject *message) {
        if (last)
            json_object_unref(last);
        last = json_object_ref(message);
        ++sent;
        return true;
    }
    ~Sink() {
        if (last)
            json_object_unref(last);
    }
    Dialogue model(const EvaContext &current = context) {
        return {current, [this](JsonObject *owned) {
                    g_autoptr(JsonObject) msg = owned;
                    return take(msg);
                }};
    }
};
JsonObject *response(const string &id, const char *status, const char *reply = nullptr) {
    auto *o = json_object_new();
    json_object_set_string_member(o, "type", "dialogue");
    json_object_set_object_member(o, "context", context.encode());
    json_object_set_string_member(o, "turn_id", id.c_str());
    json_object_set_string_member(o, "status", status);
    if (reply)
        json_object_set_string_member(o, "reply", reply);
    else
        json_object_set_null_member(o, "reply");
    return o;
}
void turns() {
    Sink sink;
    auto d = sink.model();
    assert(!d.start("") && !d.start(" \n　") && !d.start(string(8190, 'a') + "字") && !sink.sent);
    assert(!d.start(string("x\0y", 3)));
    assert(d.start("问题") && d.waiting() && !d.start("again"));
    assert(sink.sent == 1 && json_object_get_size(sink.last) == 5);
    assert(value(sink.last, "type") == "dialogue_start" && value(sink.last, "text") == "问题");
    assert(context.matches(sink.last) &&
           JSON_NODE_HOLDS_NULL(json_object_get_member(sink.last, "approved_selection")));
    auto first = value(sink.last, "turn_id");
    g_autoptr(JsonObject) late = response(first, "generated", "unexpected");
    d.cancel();
    d.cancel();
    assert(!d.waiting() && sink.sent == 2 && value(sink.last, "type") == "dialogue_cancel");
    assert(json_object_get_size(sink.last) == 2 && value(sink.last, "turn_id") == first);
    assert(d.start(string(8192, 'x')));
    auto second = value(sink.last, "turn_id");
    assert(first != second && d.observe(late) == Change::None);
    g_autoptr(JsonObject) pending = response(second, "generating");
    assert(d.observe(pending) == Change::Turn && d.waiting());
    g_autoptr(JsonObject) wrong = response(second, "generated", "stale");
    json_object_set_int_member(json_object_get_object_member(wrong, "context"), "revision", 6);
    assert(d.observe(wrong) == Change::None && d.waiting() && d.reply.empty());
    g_autoptr(JsonObject) good = response(second, "offline", "你好");
    assert(d.observe(good) == Change::Turn && d.reply == "你好" && !d.waiting());
    assert(d.observe(good) == Change::None && sink.sent == 3);
    d.displayed();
    d.displayed();
    assert(sink.sent == 4 && value(sink.last, "type") == "dialogue_displayed");
    assert(json_object_get_size(sink.last) == 2 && value(sink.last, "turn_id") == second);
    assert(d.start("hello"));
    g_autoptr(JsonObject) prev =
        response(value(sink.last, "turn_id"), "generated_for_previous_context", "earlier");
    assert(d.observe(prev) == Change::Turn && d.reply.empty() && !d.waiting());
    d.displayed();
    assert(sink.sent == 5);
}
JsonObject *entry(char cursor = 'a') {
    g_autoptr(JsonNode) node =
        json_from_string(R"({"turn_id":"prior","created_at_ms":120000,"route":"text","text":"shown",
        "input":"question","reply":"answer","generated":true,"displayed":true,"interrupted":false,
        "finished":true,"end":"response_complete","recovered_after_restart":false,
        "generated_samples":null,"confirmed_played_samples":null,"receipts":null})",
                         nullptr);
    auto *e = json_node_dup_object(node);
    auto *source = context.encode();
    json_object_set_int_member(source, "revision", 3);
    json_object_set_object_member(e, "source", source);
    json_object_set_string_member(e, "cursor", string(64, cursor).c_str());
    return e;
}
JsonObject *page(JsonObject *request, JsonObject *item) {
    auto *o = json_object_new();
    json_object_set_string_member(o, "type", "dialogue_history");
    json_object_set_object_member(o, "context",
                                  json_object_ref(json_object_get_object_member(request, "context")));
    json_object_set_string_member(o, "scope", value(request, "scope").c_str());
    json_object_set_int_member(o, "request_id", json_object_get_int_member(request, "request_id"));
    json_object_set_string_member(o, "status", "ok");
    auto *a = json_array_new();
    json_array_add_object_element(a, item);
    json_object_set_array_member(o, "entries", a);
    json_object_set_null_member(o, "next_before");
    return o;
}
void task_history() {
    Sink sink;
    const EvaContext bound{"host", "pane", "project", 7, "task-1"};
    auto check = [&](const EvaContext &current, const char *scope, EvaContext source, bool shown) {
        auto d = sink.model(current);
        auto sent = sink.sent;
        d.load(scope, false);
        assert(d.loading() && sink.sent == sent + 1 && value(sink.last, "scope") == scope);
        assert(current.matches(sink.last));
        auto *item = entry();
        source.revision = 3;
        json_object_set_object_member(item, "source", source.encode());
        g_autoptr(JsonObject) reply = page(sink.last, item);
        if (!current.task_id.empty()) {
            json_object_set_object_member(reply, "context", context.encode());
            assert(d.observe(reply) == Change::None && d.loading() && d.history.empty());
            json_object_set_object_member(reply, "context", current.encode());
        }
        assert(d.observe(reply) == Change::Page && !d.loading());
        assert(shown ? d.history.find("answer") != string::npos : d.history.empty());
    };
    check(bound, "context", bound, true);
    check(bound, "context", context, false);
    check(context, "context", bound, false);
    auto other = bound;
    other.task_id = "task-2";
    check(bound, "context", other, false);
    check(bound, "task", other, false);
    check(bound, "project", other, true);
    other = bound;
    other.host_id = "other-host";
    other.pane_id = "other-pane";
    check(bound, "context", other, false);
    check(bound, "task", other, true);
    other.project_id = "other-project";
    check(bound, "task", other, false);
    auto unscoped = bound;
    unscoped.project_id.clear();
    check(unscoped, "task", other, false);
    other.project_id.clear();
    check(unscoped, "task", other, true);
}
void history() {
    Sink sink;
    auto d = sink.model();
    d.load("task", false);
    d.load("context", true);
    assert(!sink.sent);
    d.load("context", false);
    d.load("context", false);
    assert(d.loading() && sink.sent == 1 && value(sink.last, "type") == "dialogue_history");
    assert(JSON_NODE_HOLDS_NULL(json_object_get_member(sink.last, "before")));
    g_autoptr(JsonObject) first = page(sink.last, entry());
    json_object_set_string_member(first, "next_before", string(64, 'a').c_str());
    json_object_set_string_member(first, "scope", "voice");
    assert(d.observe(first) == Change::None && d.loading());
    json_object_set_string_member(first, "scope", "context");
    assert(d.observe(first) == Change::Page && d.older() && d.history.find("answer") != string::npos);
    d.load("context", true);
    assert(d.loading() && value(sink.last, "before") == string(64, 'a'));
    assert(d.observe(first) == Change::None && d.loading());
    g_autoptr(JsonObject) older = page(sink.last, entry('b'));
    assert(d.observe(older) == Change::Page && !d.older());
    assert(d.history.find("answer") != d.history.rfind("answer"));
    d.load("context", false);
    g_autoptr(JsonObject) delayed = page(sink.last, entry());
    g_autoptr(JsonObject) hidden = json_object_new();
    json_object_set_string_member(hidden, "type", "dialogue_history_withdrawn");
    assert(d.observe(hidden) == Change::Withdrawn && !d.loading() && d.history.empty());
    auto reopened = sink.model();
    reopened.load("context", false);
    assert(reopened.observe(delayed) == Change::None && reopened.history.empty());
    for (int i = 0; i < 7; ++i) {
        d.load(i == 2 ? "project" : i == 3 ? "voice" : "context", false);
        auto *e = entry();
        g_autoptr(JsonObject) bad = page(sink.last, e);
        auto *source = json_object_get_object_member(e, "source");
        auto *items = json_object_get_array_member(bad, "entries");
        if (i == 0)
            json_object_set_string_member(source, "pane_id", "other");
        if (i == 1)
            json_object_set_string_member(e, "text", "withheld_outside_origin");
        if (i == 2)
            json_object_set_string_member(source, "project_id", "another");
        if (i == 3) {
            json_object_set_string_member(e, "route", "voice");
            json_object_set_null_member(e, "source");
        }
        if (i == 4)
            json_array_add_object_element(items, entry());
        if (i == 5)
            json_object_set_string_member(bad, "next_before", "nope");
        if (i == 6)
            for (char c = '0'; c < '8'; ++c)
                json_array_add_object_element(items, entry(c));
        assert(d.observe(bad) == Change::Page && d.history.empty() && !d.older());
    }
    d.load("voice", false);
    auto *voice = entry();
    json_object_set_string_member(voice, "route", "voice");
    json_object_set_string_member(voice, "text", "not_recorded");
    for (auto key : {"source", "input", "reply"})
        json_object_set_null_member(voice, key);
    g_autoptr(JsonObject) activity = page(sink.last, voice);
    assert(d.observe(activity) == Change::Page && d.history.find("No transcript") != string::npos);
    d.load("project", false);
    auto *project = entry();
    json_object_set_string_member(json_object_get_object_member(project, "source"), "pane_id", "other");
    g_autoptr(JsonObject) other = page(sink.last, project);
    assert(d.observe(other) == Change::Page && d.history.find("answer") != string::npos);
    d.clear_history();
    for (int i = 0; i < 4; ++i) {
        d.load("context", i > 0);
        g_autoptr(JsonObject) batch = page(sink.last, entry());
        auto *items = json_object_get_array_member(batch, "entries");
        for (unsigned j = 0; j < 8; ++j) {
            if (j)
                json_array_add_object_element(items, entry());
            auto id = string(62, 'a') + to_string(10 + i * 8 + j);
            json_object_set_string_member(json_array_get_object_element(items, j), "cursor", id.c_str());
            if (j == 7)
                json_object_set_string_member(batch, "next_before", id.c_str());
        }
        assert(d.observe(batch) == Change::Page && d.older() == (i < 3));
    }
    auto count = sink.sent;
    d.load("context", true);
    assert(sink.sent == count && d.history_status.find("32 turns") != string::npos);
}
GtkWidget *find_button(GtkWidget *w, const string &name) {
    if (GTK_IS_BUTTON(w) && !g_strcmp0(gtk_button_get_label(GTK_BUTTON(w)), name.c_str()))
        return w;
    for (auto *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c))
        if (auto *found = find_button(c, name))
            return found;
    return nullptr;
}
GtkDropDown *history_scope(GtkWidget *w) {
    if (GTK_IS_DROP_DOWN(w))
        return GTK_DROP_DOWN(w);
    for (auto *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c))
        if (auto *found = history_scope(c))
            return found;
    return nullptr;
}
void mode(const shared_ptr<EvaChannel> &channel, bool paused) {
    g_autoptr(JsonNode) obj = json_from_string(
        R"({"type":"conversation_context","conversation_id":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
        "turn_id":null,"selection_expires_in_ms":null,"used_turn_ids":[]})",
        nullptr);
    auto *msg = json_node_get_object(obj);
    json_object_set_boolean_member(msg, "paused", paused);
    json_object_set_object_member(msg, "context", channel->context().encode());
    channel->receive(msg);
}
void widgets() {
    Sink s;
    auto channel = make_shared<EvaChannel>(context, [&](JsonObject *body) { return s.take(body); });
    auto *windows = gtk_window_get_toplevels();
    auto *parent = GTK_WINDOW(gtk_window_new());
    gtk_window_present(parent);
    auto count = g_list_model_get_n_items(windows);
    eva_dialogue(parent, channel, "preview");
    eva_dialogue(parent, channel, "replacement");
    assert(s.sent == 1 && value(s.last, "action") == "pause" &&
           g_list_model_get_n_items(windows) == count + 1);
    g_autoptr(GtkWindow) dialog = GTK_WINDOW(g_list_model_get_item(windows, count));
    auto *send = find_button(GTK_WIDGET(dialog), "Send");
    assert(send && !gtk_widget_is_sensitive(send));
    g_signal_emit_by_name(send, "clicked");
    mode(channel, false);
    assert(s.sent == 1 && !gtk_widget_is_sensitive(send));
    mode(channel, true);
    assert(gtk_widget_is_sensitive(send));
    auto *draft = gtk_window_get_focus(dialog);
    assert(GTK_IS_TEXT_VIEW(draft));
    g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(draft);
    for (guint i = 0; i < g_list_model_get_n_items(controllers); ++i) {
        g_autoptr(GtkEventController) c = GTK_EVENT_CONTROLLER(g_list_model_get_item(controllers, i));
        if (!GTK_IS_EVENT_CONTROLLER_KEY(c) ||
            gtk_event_controller_get_propagation_phase(c) != GTK_PHASE_CAPTURE)
            continue;
        gboolean handled = false;
        g_signal_emit_by_name(c, "key-pressed", GDK_KEY_Return, 0, 0, &handled);
        assert(!handled && s.sent == 1);
        g_signal_emit_by_name(c, "key-pressed", GDK_KEY_Return, 0, GDK_CONTROL_MASK, &handled);
        assert(handled && s.sent == 2);
        g_signal_emit_by_name(c, "key-pressed", GDK_KEY_KP_Enter, 0, GDK_CONTROL_MASK, &handled);
        assert(handled && s.sent == 2);
        break;
    }
    assert(s.sent == 2);
    g_signal_emit_by_name(send, "clicked");
    assert(value(s.last, "text") == "preview" && s.sent == 2);
    auto *book = GTK_NOTEBOOK(gtk_window_get_child(dialog));
    gtk_notebook_set_current_page(book, 1);
    auto *scope = history_scope(GTK_WIDGET(book));
    assert(scope && g_list_model_get_n_items(gtk_drop_down_get_model(scope)) == 3);
    g_autoptr(JsonObject) reply = response(value(s.last, "turn_id"), "generated", "Answer");
    channel->receive(reply);
    assert(s.sent == 2);
    gtk_notebook_set_current_page(book, 0);
    assert(s.sent == 3 && value(s.last, "type") == "dialogue_displayed");
    gtk_notebook_set_current_page(book, 2);
    auto click = [&](const char *title) {
        auto *button = find_button(GTK_WIDGET(book), title);
        assert(button && gtk_widget_is_sensitive(button) && gtk_widget_is_visible(button));
        g_signal_emit_by_name(button, "clicked");
    };
    click("Resume");
    click("Go back");
    click("Offer move");
    click("Go back");
    click("Reset conversation");
    click("Go back");
    click("Resume");
    assert(s.sent == 3 && !gtk_widget_is_sensitive(send));
    click("Allow continuous dialogue");
    assert(s.sent == 4 && value(s.last, "action") == "resume");
    mode(channel, false);
    assert(gtk_widget_is_sensitive(send));
    gtk_notebook_set_current_page(book, 0);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(draft)), "Next question", -1);
    click("Send");
    assert(s.sent == 5 && value(s.last, "type") == "dialogue_start" && json_object_get_size(s.last) == 5);
    g_autoptr(JsonNode) sources = json_from_string(R"({"type":"conversation_context",
        "conversation_id":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","paused":false,"selection_expires_in_ms":null,
        "used_turn_ids":["old"],"used_turns":[{"turn_id":"old","user":"earlier question","assistant":"earlier reply"}]})",
                                                   nullptr);
    auto *message = json_node_get_object(sources);
    json_object_set_object_member(message, "context", context.encode());
    json_object_set_string_member(message, "turn_id", value(s.last, "turn_id").c_str());
    channel->receive(message);
    gtk_notebook_set_current_page(book, 2);
    auto *scroller = gtk_widget_get_last_child(gtk_notebook_get_nth_page(book, 2));
    auto *view = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(scroller));
    auto *source_text = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
    assert(!gtk_text_buffer_get_char_count(source_text));
    click("Review sources");
    assert(gtk_text_buffer_get_char_count(source_text) > 0);
    click("Hide sources");
    assert(!gtk_text_buffer_get_char_count(source_text) && s.sent == 5);
    gtk_notebook_set_current_page(book, 0);
    click("Cancel");
    gtk_notebook_set_current_page(book, 2);
    click("Pause");
    assert(s.sent == 7 && value(s.last, "action") == "pause");
    mode(channel, true);
    click("Offer move");
    click("Create code");
    assert(s.sent == 8 && value(s.last, "type") == "conversation_transfer_export");
    channel->invalidate();
    assert(!gtk_widget_get_mapped(GTK_WIDGET(dialog)));
    auto bound = context;
    bound.task_id = "task-1";
    channel = make_shared<EvaChannel>(bound, [&](JsonObject *body) { return s.take(body); });
    eva_dialogue(parent, channel);
    assert(s.sent == 9 && value(s.last, "action") == "pause");
    mode(channel, true);
    g_autoptr(GtkWindow) task_dialog = GTK_WINDOW(g_list_model_get_item(windows, count));
    book = GTK_NOTEBOOK(gtk_window_get_child(task_dialog));
    gtk_notebook_set_current_page(book, 1);
    scope = history_scope(GTK_WIDGET(book));
    assert(scope && g_list_model_get_n_items(gtk_drop_down_get_model(scope)) == 4);
    gtk_drop_down_set_selected(scope, 1);
    assert(s.sent == 9);
    auto *load = find_button(GTK_WIDGET(book), "Load history");
    assert(load);
    g_signal_emit_by_name(load, "clicked");
    assert(s.sent == 10 && value(s.last, "scope") == "task" && bound.matches(s.last));
    channel->invalidate();
    gtk_window_destroy(parent);
}
} // namespace
int main() {
    turns();
    history();
    task_history();
    if (gtk_init_check())
        widgets();
}
