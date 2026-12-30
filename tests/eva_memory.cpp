#include "eva_memory.hpp"
#include "eva_channel.hpp"
#include <cassert>
#include <iostream>
#include <string_view>

using namespace std;
using namespace temper;
namespace {
using Object = shared_ptr<JsonObject>;
Object parse(const string &s) {
    g_autoptr(JsonNode) node = json_from_string(s.c_str(), nullptr);
    assert(node && JSON_NODE_HOLDS_OBJECT(node));
    return Object(json_node_dup_object(node), json_object_unref);
}
string encode(JsonObject *o) {
    g_autoptr(JsonNode) node = json_node_new(JSON_NODE_OBJECT);
    json_node_set_object(node, o);
    g_autofree char *s = json_to_string(node, false);
    return s;
}
string field(JsonObject *o, const char *k) {
    return json_object_get_string_member(o, k);
}
JsonObject *child(JsonObject *o, const char *k) {
    return json_object_get_object_member(o, k);
}
GtkWidget *find(GtkWidget *widget, string_view name) {
    if (GTK_IS_BUTTON(widget)) {
        auto *title = gtk_button_get_label(GTK_BUTTON(widget));
        if (title && name == title)
            return widget;
    }
    if (GTK_IS_DROP_DOWN(widget)) {
        auto *model = gtk_drop_down_get_model(GTK_DROP_DOWN(widget));
        if (GTK_IS_STRING_LIST(model) && g_list_model_get_n_items(model)) {
            string_view first = gtk_string_list_get_string(GTK_STRING_LIST(model), 0);
            if ((name == "scope" && first == "Choose a scope") || (name == "kind" && first == "Note") ||
                (name == "archive kind" && first == "Project"))
                return widget;
        }
    }
    if (GTK_IS_EXPANDER(widget))
        return find(gtk_expander_get_child(GTK_EXPANDER(widget)), name);
    if (GTK_IS_ENTRY(widget)) {
        auto *p = gtk_entry_get_placeholder_text(GTK_ENTRY(widget));
        if (p && name == p)
            return widget;
    }
    if (GTK_IS_TEXT_VIEW(widget) &&
        name == (gtk_text_view_get_editable(GTK_TEXT_VIEW(widget)) ? "value" : "details"))
        return widget;
    for (auto *w = gtk_widget_get_first_child(widget); w; w = gtk_widget_get_next_sibling(w))
        if (auto *match = find(w, name))
            return match;
    return nullptr;
}
const string digest(64, 'a');
struct Fixture {
    vector<Object> sent;
    GtkWindow *parent = GTK_WINDOW(gtk_window_new());
    GtkWindow *dialog = nullptr;
    shared_ptr<EvaChannel> channel;
    explicit Fixture(string project = "proj", bool extended = false, string task = {}) {
        channel = make_shared<EvaChannel>(
            EvaContext{"local", "pane", std::move(project), 7, std::move(task)},
            [this](JsonObject *body) {
                sent.push_back(parse(encode(body)));
                return true;
            },
            extended);
        open();
    }
    void open() {
        auto before = sent.size();
        eva_memory(parent, channel);
        eva_memory(parent, channel);
        auto *windows = gtk_window_get_toplevels();
        for (unsigned i = 0; i < g_list_model_get_n_items(windows); ++i) {
            g_autoptr(GtkWindow) w = GTK_WINDOW(g_list_model_get_item(windows, i));
            if (gtk_window_get_transient_for(w) == parent) {
                assert(!dialog);
                dialog = w;
            }
        }
        assert(dialog && sent.size() == before);
    }
    void close() {
        gtk_window_destroy(dialog);
        dialog = nullptr;
    }
    ~Fixture() { gtk_window_destroy(parent); }
    GtkWidget *get(string_view name) const {
        auto *w = find(GTK_WIDGET(dialog), name);
        assert(w);
        return w;
    }
    void click(string_view name) { g_signal_emit_by_name(get(name), "clicked"); }
    void input(string_view name, const string &s) {
        auto *w = get(name);
        if (GTK_IS_TEXT_VIEW(w))
            gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(w)), s.c_str(), -1);
        else
            gtk_editable_set_text(GTK_EDITABLE(w), s.c_str());
    }
    string details() {
        auto *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(get("details")));
        GtkTextIter a, z;
        gtk_text_buffer_get_bounds(b, &a, &z);
        g_autofree char *s = gtk_text_buffer_get_text(b, &a, &z, false);
        return s;
    }
    JsonObject *last(string_view type) const {
        assert(!sent.empty() && field(sent.back().get(), "type") == type);
        auto *msg = sent.back().get();
        bool bare = type == "memory_cancel" || type == "memory_pause" || type == "memory_scopes";
        assert(bare ? !json_object_has_member(msg, "context") : channel->context().matches(msg));
        return msg;
    }
    void receive(Object msg, bool stale = false) {
        auto *context = channel->context().encode();
        if (stale)
            json_object_set_int_member(context, "revision", 6);
        json_object_set_object_member(msg.get(), "context", context);
        eva_memory_observe(channel, msg.get());
        channel->receive(msg.get());
    }
    Object review(int id = 19, string kind = {}) {
        auto change = encode(child(last(kind.empty() ? "memory_propose" : "memory_propose_typed"), "change"));
        auto msg = parse(R"({"type":"memory_review","review":{"generation":0,"id":)" + to_string(id) +
                         R"(,"digest":")" + digest + R"(","change":)" + change + "}}");
        if (!kind.empty()) {
            json_object_set_string_member(msg.get(), "type", "memory_typed_review");
            json_object_set_string_member(msg.get(), "kind", kind.c_str());
        }
        return msg;
    }
    void outcome(const string &status) {
        auto msg = parse(R"({"type":"memory_result","review_id":null,"status":")" + status + "\"}");
        eva_memory_observe(channel, msg.get());
        channel->receive(msg.get());
    }
    void result(int id, string status) {
        auto m = parse(R"({"type":"memory_result","review_id":)" + to_string(id) + R"(,"status":")" + status +
                       "\"}");
        channel->receive(m.get());
    }
    void page(int id, bool more = true, bool paused = false, bool stale = false) {
        string cursor = more ? to_string(id) : "null";
        auto msg = parse(
            R"({"type":"memory_list","scope":{"kind":"project","id":"proj"},"entries":[{"id":)" +
            to_string(id) +
            R"(,"scope":{"kind":"project","id":"proj"},"key":"theme","value":"dark","revision":4,"created_at":12,"source_event_id":"manual","consent_status":"approved","expires_at":1234567890123}],"next_before_id":)" +
            cursor + R"(,"paused":)" + (paused ? "true" : "false") + "}");
        if (channel->extended()) {
            auto *entries = json_object_get_array_member(msg.get(), "entries");
            auto *wrapper = json_object_new();
            json_object_set_object_member(wrapper, "entry",
                                          json_object_ref(json_array_get_object_element(entries, 0)));
            json_object_set_null_member(wrapper, "metadata");
            json_array_remove_element(entries, 0);
            json_array_add_object_element(entries, wrapper);
            json_object_set_string_member(msg.get(), "type", "memory_list_with_metadata");
        }
        receive(msg, stale);
    }
};

void reopen() {
    for (bool extended : {false, true}) {
        Fixture f("proj", extended);
        f.input("Search keys or values", "private");
        f.click("List");
        f.close();
        f.open();
        f.close();
        f.open();
        assert(!gtk_widget_is_sensitive(f.get("List")));
        f.page(9, true, false, true);
        auto wrong = parse(
            R"({"type":"memory_list","scope":{"kind":"global"},"entries":[],"paused":false,"next_before_id":null})");
        if (extended)
            json_object_set_string_member(wrong.get(), "type", "memory_list_with_metadata");
        f.receive(wrong);
        f.click("List");
        assert(f.sent.size() == 1 && !gtk_widget_is_sensitive(f.get("List")));
        f.page(9);
        assert(f.sent.size() == 1 && gtk_widget_is_sensitive(f.get("List")));
        assert(!gtk_widget_is_sensitive(f.get("Next")) &&
               gtk_widget_is_sensitive(f.get("e.g. editor.theme")));
        auto *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(f.get("value")));
        assert(!gtk_text_buffer_get_char_count(buffer));
        f.input("Search keys or values", "public");
        f.click("List");
        assert(field(f.last("memory_list"), "query") == "public");
        f.page(8);
        assert(gtk_text_buffer_get_char_count(buffer) == 4 && gtk_widget_is_sensitive(f.get("Next")));
        // A reply received while no dialog exists must not stall the next open.
        f.click("Next");
        f.close();
        f.page(7, false);
        f.open();
        assert(gtk_widget_is_sensitive(f.get("List")) && !gtk_widget_is_sensitive(f.get("Next")));
        f.click("List");
        f.close();
        f.outcome("memory_storage_failure");
        f.open();
        assert(gtk_widget_is_sensitive(f.get("List")));
    }
    Fixture f;
    f.click("Review clearing scope");
    f.receive(f.review());
    f.close();
    f.last("memory_cancel");
    f.open();
    f.result(22, "cancelled");
    assert(!gtk_widget_is_sensitive(f.get("List")));
    f.result(19, "cancelled");
    assert(gtk_widget_is_sensitive(f.get("List")));
    f.click("Discover scopes");
    f.close();
    f.open();
    f.channel->receive(
        parse(R"({"type":"memory_scopes","scopes":[{"kind":"project","id":"older"}],"next_after":null})")
            .get());
    assert(gtk_widget_is_sensitive(f.get("List")) && !gtk_widget_is_sensitive(f.get("Review access")));
}

void create() {
    Fixture f("");
    assert(!gtk_widget_is_sensitive(f.get("List")));
    gtk_drop_down_set_selected(GTK_DROP_DOWN(f.get("scope")), 1);
    f.input("e.g. editor.theme", "wrong key");
    f.input("value", "test");
    f.click("Review creation");
    f.input("e.g. editor.theme", "theme");
    f.input("value", string(8192, 'z') + "中");
    f.click("Review creation");
    assert(f.sent.empty());
    f.input("value", "line\n中文\u202eX");
    f.click("Review creation");
    auto *c = child(f.last("memory_propose"), "change");
    assert(field(c, "operation") == "put" && field(child(c, "scope"), "kind") == "global");
    assert(json_object_get_null_member(c, "expected_revision") &&
           json_object_get_null_member(c, "expires_at"));
    assert(g_uuid_string_is_valid(json_object_get_string_member(c, "source_event_id")));
    f.click("Review creation");
    f.receive(f.review(), true);
    auto swapped = f.review();
    json_object_set_string_member(child(child(swapped.get(), "review"), "change"), "value", "different");
    f.receive(swapped);
    auto bad = f.review();
    json_object_set_string_member(child(bad.get(), "review"), "digest", "bad");
    f.receive(bad);
    f.click("Approve this change");
    assert(f.sent.size() == 1 && !gtk_widget_is_sensitive(f.get("Approve this change")));
    f.receive(f.review());
    assert(f.sent.size() == 1 && gtk_widget_is_sensitive(f.get("Approve this change")));
    auto text = f.details();
    assert(text.find(digest) != string::npos && text.find("中文") != string::npos &&
           text.find("\\u202e") != string::npos);
    f.receive(f.review(22));
    f.click("Approve this change");
    f.click("Approve this change");
    auto *a = f.last("memory_approve");
    assert(f.sent.size() == 2 && field(a, "digest") == digest &&
           json_object_get_int_member(a, "review_id") == 19);
    f.result(20, "committed");
    f.click("List");
    assert(f.sent.size() == 2);
    f.result(19, "committed");
    assert(f.details().empty() && !gtk_widget_is_sensitive(f.get("Approve this change")));
}

void edit_and_delete() {
    Fixture f;
    f.input("Search keys or values", "theme");
    f.click("List");
    auto *request = f.last("memory_list");
    assert(field(child(request, "scope"), "id") == "proj" && field(request, "query") == "theme");
    assert(json_object_get_null_member(request, "before_id"));
    f.receive(parse(
        R"({"type":"memory_list","scope":{"kind":"global"},"entries":[],"paused":false,"next_before_id":null})"));
    f.click("List");
    assert(f.sent.size() == 1);
    f.page(9);
    assert(gtk_widget_is_sensitive(f.get("Next")));
    f.click("Next");
    assert(json_object_get_int_member(f.last("memory_list"), "before_id") == 9);
    f.page(9);
    f.click("List");
    assert(f.sent.size() == 2);
    f.page(8, false);
    assert(!gtk_widget_is_sensitive(f.get("Next")) && !gtk_widget_is_sensitive(f.get("e.g. editor.theme")));
    f.input("value", "light");
    f.click("Review edit");
    auto *c = child(f.last("memory_propose"), "change");
    assert(json_object_get_int_member(c, "expected_revision") == 4 &&
           json_object_get_int_member(c, "expires_at") == 1234567890123);
    f.receive(f.review());
    assert(f.details().find("dark") != string::npos && f.details().find("light") != string::npos);
    f.click("Cancel change");
    assert(json_object_get_int_member(f.last("memory_cancel"), "review_id") == 19);
    f.result(19, "cancelled");
    f.click("List");
    f.page(8, false, true);
    assert(!gtk_widget_is_sensitive(f.get("Review edit")));
    f.click("Review deletion");
    c = child(f.last("memory_propose"), "change");
    assert(field(c, "operation") == "delete" && json_object_get_int_member(c, "id") == 8 &&
           json_object_get_int_member(c, "expected_revision") == 4);
    f.receive(f.review(19));
    assert(!gtk_widget_is_sensitive(f.get("Approve this change")));
    f.receive(f.review(20));
    assert(f.details().find("dark") != string::npos && f.details().find("Delete") != string::npos);
    f.click("Approve this change");
    f.last("memory_approve");
    auto conflict = parse(R"({"type":"memory_result","review_id":null,"status":"memory_conflict"})");
    f.channel->receive(conflict.get());
    assert(!gtk_widget_is_sensitive(f.get("Approve this change")));
    f.channel->invalidate();
}

void changed_draft() {
    Fixture f;
    f.input("e.g. editor.theme", "theme");
    f.input("value", "new");
    f.click("Review creation");
    f.receive(f.review());
    f.input("value", "different");
    f.click("Approve this change");
    assert(f.sent.size() == 1 && !gtk_widget_is_sensitive(f.get("Approve this change")));
    f.click("Cancel change");
    f.last("memory_cancel");
}

void withdraw() {
    for (bool disconnect : {true, false}) {
        Fixture f;
        f.click("List");
        f.page(1, false);
        f.click("Review deletion");
        f.receive(f.review());
        if (disconnect) {
            f.channel->invalidate();
            assert(f.sent.size() == 2);
        } else {
            gtk_window_destroy(f.dialog);
            f.last("memory_cancel");
        }
    }
}

void typed_and_confidence() {
    Fixture f("proj", true, "build");
    gtk_drop_down_set_selected(GTK_DROP_DOWN(f.get("scope")), 2);
    f.click("List");
    auto *scope = child(f.last("memory_list"), "scope");
    assert(field(scope, "kind") == "task" && field(scope, "id") == "build");
    auto page = parse(R"({"type":"memory_list_with_metadata","scope":{"kind":"task","id":"build"},
        "entries":[{"entry":{"id":9,"scope":{"kind":"task","id":"build"},"key":"deploy",
        "value":"old","revision":4,"created_at":12,"source_event_id":"manual",
        "consent_status":"confirmed","expires_at":null},"metadata":{"kind":"procedure",
        "origin":"eva_suggestion","source_refs":["source-1"],"updated_at":20,
        "confidence":{"permille":750,"assessed_at":24,"half_life_ms":123,"effective_permille":375}}}],
        "next_before_id":null,"paused":false})");
    auto *row = json_array_get_object_element(json_object_get_array_member(page.get(), "entries"), 0);
    auto *meta = child(row, "metadata");
    auto *entry = child(row, "entry");
    f.receive(page, true);
    json_object_set_string_member(meta, "kind", "unknown");
    f.receive(page);
    f.click("List");
    assert(f.sent.size() == 1);
    json_object_set_string_member(meta, "kind", "procedure");
    f.receive(page);
    assert(gtk_drop_down_get_selected(GTK_DROP_DOWN(f.get("kind"))) == 4);
    f.input("value", "edited");
    f.click("Review edit");
    assert(field(f.last("memory_propose_typed"), "kind") == "procedure");
    f.receive(f.review(1, "preference"));
    f.click("Approve this change");
    assert(f.sent.size() == 2);
    f.receive(f.review(1, "procedure"));
    assert(f.details().find("procedure") != string::npos && f.details().find("source-1") != string::npos);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(f.get("kind")), 0);
    f.click("Approve this change");
    assert(f.sent.size() == 2);
    f.click("Cancel change");
    f.result(1, "cancelled");
    f.click("Review edit");
    assert(field(f.last("memory_propose_typed"), "kind") == "note");
    f.receive(f.review(2, "note"));
    f.click("Cancel change");
    f.result(2, "cancelled");

    auto count = f.sent.size();
    for (auto s : {"1001", "-1", "1.4", "12x"}) {
        f.input("Score 0–1000", s);
        f.click("Review confidence");
    }
    f.input("Score 0–1000", "920");
    for (auto s : {"0", "-1", "99999999999999"}) {
        f.input("Half-life in days (optional)", s);
        f.click("Review confidence");
    }
    assert(f.sent.size() == count);
    f.input("Half-life in days (optional)", "2");
    f.click("Review confidence");
    auto *change = child(f.last("memory_propose"), "change");
    assert(field(change, "operation") == "set_confidence" &&
           json_object_get_int_member(change, "expected_revision") == 4 &&
           json_object_get_int_member(change, "confidence_permille") == 920 &&
           json_object_get_int_member(change, "half_life_ms") == 172800000);
    f.receive(f.review(3)); // missing target
    auto wrong = f.review(3);
    auto other = parse(encode(entry));
    json_object_set_string_member(other.get(), "value", "different");
    json_object_set_object_member(child(wrong.get(), "review"), "target", json_object_ref(other.get()));
    f.receive(wrong);
    f.click("Approve this change");
    assert(f.sent.size() == count + 1);
    auto correct = f.review(3);
    json_object_set_object_member(child(correct.get(), "review"), "target", json_object_ref(entry));
    f.receive(correct);
    assert(f.details().find("920") != string::npos && f.details().find("old") != string::npos);
    f.click("Cancel change");
    f.result(3, "cancelled");
    f.input("Score 0–1000", "");
    f.click("Review confidence");
    f.last("memory_cancel"); // never allow a half-life without a score
    f.input("Half-life in days (optional)", "");
    f.click("Review confidence");
    change = child(f.last("memory_propose"), "change");
    assert(json_object_get_null_member(change, "confidence_permille") &&
           !json_object_has_member(change, "half_life_ms"));
}

void management_access() {
    Fixture f;
    f.click("Discover scopes");
    assert(json_object_get_null_member(f.last("memory_scopes"), "after"));
    f.channel->receive(parse(R"({"type":"memory_scopes","scopes":[{"kind":"global"},
        {"kind":"project","id":"proj"}],"next_after":"project:proj"})")
                           .get());
    assert(!gtk_widget_is_sensitive(f.get("Review access")));
    f.click("Next scopes");
    assert(field(f.last("memory_scopes"), "after") == "project:proj");
    f.channel->receive(parse(R"({"type":"memory_scopes","scopes":[{"kind":"task","id":"older"}],
        "next_after":null})")
                           .get());
    f.click("Review access");
    auto *scope = child(f.last("memory_scope_review_requested"), "scope");
    assert(field(scope, "kind") == "task" && field(scope, "id") == "older");
    auto review = parse(R"({"type":"memory_scope_review","scope":{"kind":"task","id":"older"},
                          "review_id":"scope-123","digest":")" +
                        digest + "\"}");
    f.receive(review, true);
    json_object_set_string_member(child(review.get(), "scope"), "kind", "project");
    f.receive(review);
    f.click("Approve this change");
    assert(f.sent.size() == 3);
    json_object_set_string_member(child(review.get(), "scope"), "kind", "task");
    f.receive(review);
    assert(f.details().find("task:older") != string::npos);
    f.click("Cancel change");
    assert(f.sent.size() == 3);
    f.input("Exact scope ID", "older");
    gtk_drop_down_set_selected(GTK_DROP_DOWN(f.get("archive kind")), 1);
    f.click("Review typed scope");
    f.last("memory_scope_review_requested");
    json_object_set_string_member(review.get(), "review_id", "scope-124");
    f.receive(review);
    f.click("Approve management access");
    auto *approval = f.last("memory_scope_approve");
    assert(field(approval, "digest") == digest && field(approval, "review_id") == "scope-124");
    f.outcome("paused");
    f.click("List");
    assert(f.sent.size() == 5);
    f.outcome("management_scope_granted_not_model_access");
    assert(f.sent.size() == 5); // no implicit read or model grant
    f.click("List");
    scope = child(f.last("memory_list"), "scope");
    assert(field(scope, "kind") == "task" && field(scope, "id") == "older");
}

void pause_and_clear() {
    Fixture f;
    f.click("Pause all writes…");
    assert(f.sent.empty());
    f.click("Cancel change");
    assert(f.sent.empty());
    f.click("Pause all writes…");
    f.click("Pause memory writes");
    assert(json_object_get_boolean_member(f.last("memory_pause"), "paused"));
    f.outcome("paused");
    gtk_drop_down_set_selected(GTK_DROP_DOWN(f.get("scope")), 2);
    assert(!gtk_widget_is_sensitive(f.get("Review creation")));
    f.input("Search keys or values", "narrow");
    f.click("Review clearing scope");
    auto *change = child(f.last("memory_propose"), "change");
    assert(json_object_get_size(change) == 2 && field(change, "operation") == "clear" &&
           field(child(change, "scope"), "kind") == "global");
    auto wrong = f.review();
    json_object_set_string_member(child(child(child(wrong.get(), "review"), "change"), "scope"), "kind",
                                  "project");
    f.receive(wrong);
    assert(!gtk_widget_is_sensitive(f.get("Approve this change")) && f.sent.size() == 2);
    f.receive(f.review());
    assert(f.details().find("global") != string::npos &&
           f.details().find("outside this search") != string::npos);
    f.click("Delete every entry in this scope");
    f.last("memory_approve");
    f.result(19, "committed");
    f.click("Resume all writes…");
    assert(f.sent.size() == 3);
    f.click("Resume memory writes");
    assert(!json_object_get_boolean_member(f.last("memory_pause"), "paused"));
    f.outcome("resumed");
    assert(gtk_widget_is_sensitive(f.get("Review creation")));
}
} // namespace
int main() {
    if (!gtk_init_check()) {
        cout << "Use Xvfb for Shared Eva memory tests\n";
        return 0;
    }
    create();
    edit_and_delete();
    changed_draft();
    withdraw();
    typed_and_confidence();
    management_access();
    pause_and_clear();
    reopen();
    cout << "Shared Eva memory checks passed\n";
}
