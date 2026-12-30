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
    if (GTK_IS_DROP_DOWN(widget) && name == "scope")
        return widget;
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
    explicit Fixture(string project = "proj") {
        channel = make_shared<EvaChannel>(EvaContext{"local", "pane", std::move(project), 7},
                                          [this](JsonObject *body) {
                                              sent.push_back(parse(encode(body)));
                                              return true;
                                          });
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
        assert(dialog && sent.empty());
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
        assert(type == "memory_cancel" ? !json_object_has_member(msg, "context")
                                       : channel->context().matches(msg));
        return msg;
    }
    void receive(Object msg, bool stale = false) {
        auto *context = channel->context().encode();
        if (stale)
            json_object_set_int_member(context, "revision", 6);
        json_object_set_object_member(msg.get(), "context", context);
        channel->receive(msg.get());
    }
    Object review(int id = 19) {
        auto change = encode(child(last("memory_propose"), "change"));
        return parse(R"({"type":"memory_review","review":{"generation":0,"id":)" + to_string(id) +
                     R"(,"digest":")" + digest + R"(","change":)" + change + "}}");
    }
    void result(int id, string status) {
        auto m = parse(R"({"type":"memory_result","review_id":)" + to_string(id) + R"(,"status":")" + status +
                       "\"}");
        channel->receive(m.get());
    }
    void page(int id, bool more = true, bool paused = false) {
        string cursor = more ? to_string(id) : "null";
        auto msg = parse(
            R"({"type":"memory_list","scope":{"kind":"project","id":"proj"},"entries":[{"id":)" +
            to_string(id) +
            R"(,"scope":{"kind":"project","id":"proj"},"key":"theme","value":"dark","revision":4,"created_at":12,"source_event_id":"manual","consent_status":"approved","expires_at":1234567890123}],"next_before_id":)" +
            cursor + R"(,"paused":)" + (paused ? "true" : "false") + "}");
        receive(msg);
    }
};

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
    cout << "Shared Eva memory checks passed\n";
}
