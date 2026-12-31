#include "eva_dialogue.hpp"
#include "workspace_wire.hpp"
#include <cassert>
#include <filesystem>

namespace {
using namespace std;
using namespace temper;
using Object = shared_ptr<JsonObject>;
const EvaContext scope{"host", "pane", "alpha", 7, "683ea297-ead2-42b9-9925-fb25f5488e0f"};
const string cid = R"("jterm:task:v1:[\"host\",\"test\",\")" + scope.task_id + R"(\"]")";
const string packet =
    R"({"conversation":)" + cid +
    R"(,"revision":3,"goal":"目标","completed":"","remaining":"","constraints":"","materials":[)"
    R"({"id":"result","kind":"Log","label":"Test","text":"passed","truncated":true,)"
    R"("source":{"conversation":"fixture","event_id":"event:1","revision":"r1"}}]})";
atomic_bool changed{false};
atomic_int checks{0};

void until(auto ready) {
    auto limit = g_get_monotonic_time() + 5000000;
    while (!ready()) {
        assert(g_get_monotonic_time() < limit);
        g_main_context_iteration(nullptr, false);
        g_usleep(1000);
    }
}
GtkWidget *window(GtkWidget *parent, const char *title) {
    auto *list = gtk_window_get_toplevels();
    for (guint i = 0; i < g_list_model_get_n_items(list); ++i) {
        g_autoptr(GtkWindow) w = GTK_WINDOW(g_list_model_get_item(list, i));
        if (gtk_window_get_transient_for(w) == GTK_WINDOW(parent) &&
            !g_strcmp0(gtk_window_get_title(w), title))
            return GTK_WIDGET(w);
    }
    g_error("Missing dialog %s", title);
}
GtkWidget *find(GtkWidget *w, const char *name) {
    if (GTK_IS_BUTTON(w) && name && !g_strcmp0(gtk_button_get_label(GTK_BUTTON(w)), name))
        return w;
    if (!name && GTK_IS_TEXT_VIEW(w) && !gtk_text_view_get_editable(GTK_TEXT_VIEW(w)))
        return w;
    if (name && GTK_IS_LABEL(w) && !g_strcmp0(gtk_label_get_text(GTK_LABEL(w)), name))
        return gtk_widget_get_ancestor(w, GTK_TYPE_BUTTON);
    for (auto *child = gtk_widget_get_first_child(w); child; child = gtk_widget_get_next_sibling(child))
        if (auto *match = find(child, name))
            return match;
    return nullptr;
}
void click(GtkWidget *root, const char *name) {
    GtkWidget *w = nullptr;
    until([&] {
        w = find(root, name);
        return w && gtk_widget_get_mapped(w) && gtk_widget_is_sensitive(w);
    });
    g_signal_emit_by_name(w, "clicked");
}
string preview(GtkWidget *w) {
    auto *v = find(w, nullptr);
    assert(v && gtk_widget_get_mapped(v));
    auto *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(v));
    GtkTextIter a, b;
    gtk_text_buffer_get_bounds(buffer, &a, &b);
    g_autofree char *text = gtk_text_buffer_get_text(buffer, &a, &b, true);
    return text;
}
Object reply(const char *type) {
    Object o(json_object_new(), json_object_unref);
    json_object_set_string_member(o.get(), "type", type);
    json_object_set_object_member(o.get(), "context", scope.encode());
    return o;
}
string field(const Object &o, const char *key) {
    return json_object_get_string_member(o.get(), key);
}

void exercise() {
    vector<Object> sent;
    auto channel = make_shared<EvaChannel>(scope, [&](JsonObject *o) {
        sent.emplace_back(json_object_ref(o), json_object_unref);
        return true;
    });
    auto *parent = gtk_window_new();
    gtk_window_present(GTK_WINDOW(parent));
    eva_dialogue(GTK_WINDOW(parent), channel, "What changed?");
    auto *ask = window(parent, "Ask Eva");
    auto *book = GTK_NOTEBOOK(gtk_window_get_child(GTK_WINDOW(ask)));
    assert(sent.size() == 1 && field(sent.back(), "action") == "pause");
    auto mode = reply("conversation_context");
    json_object_set_string_member(mode.get(), "conversation_id", string(32, 'a').c_str());
    json_object_set_boolean_member(mode.get(), "paused", true);
    json_object_set_null_member(mode.get(), "turn_id");
    json_object_set_null_member(mode.get(), "selection_expires_in_ms");
    json_object_set_array_member(mode.get(), "used_turn_ids", json_array_new());
    channel->receive(mode.get());
    auto *page = gtk_notebook_get_nth_page(book, -1);
    assert(!g_strcmp0(gtk_notebook_get_tab_label_text(book, page), "Materials"));
    gtk_notebook_set_current_page(book, -1);
    auto *once = find(page, "Send once");
    assert(once);
    for (bool stale : {true, false}) {
        changed = false;
        auto initial = sent.size();
        auto previous = checks.load();
        click(page, "Workspace…");
        auto *browser = window(ask, "Workspace · Saved materials");
        click(browser, "Load tasks");
        click(browser, "Run   local-run");
        auto *review = find(browser, "Review question");
        until([&] { return gtk_widget_is_sensitive(review); });
        auto text = preview(browser);
        assert(text.find("event:1") != string::npos && text.find("passed") != string::npos);
        click(browser, "Review question");
        auto full = preview(page);
        assert(full.find(text) != string::npos && full.find("What changed?") != string::npos);
        assert(sent.size() == initial && checks == previous + 1 && !gtk_widget_is_sensitive(once));
        click(page, "Prepare locally");
        until([&] { return sent.size() > initial; });
        auto begin = sent.back();
        assert(checks == previous + 2 && field(begin, "type") == "workspace_context_begin" &&
               scope.matches(begin.get()));
        auto id = field(begin, "packet_id");
        auto ack = reply("workspace_context_progress");
        json_object_set_string_member(ack.get(), "packet_id", id.c_str());
        auto progress = [&](int index, size_t bytes) {
            json_object_set_int_member(ack.get(), "next_index", index);
            json_object_set_int_member(ack.get(), "received_bytes", bytes);
            channel->receive(ack.get());
        };
        progress(0, 0);
        assert(field(sent.back(), "type") == "workspace_context_chunk");
        auto wire = field(sent.back(), "text");
        string expected = R"({"schema_version":1,"project_id":"alpha",)" + packet.substr(1);
        g_autoptr(JsonNode) want = json_from_string(expected.c_str(), nullptr);
        g_autoptr(JsonNode) got = json_from_string(wire.c_str(), nullptr);
        assert(want && got && json_node_equal(want, got));
        progress(1, wire.size());
        assert(field(sent.back(), "type") == "workspace_context_review" && !gtk_widget_is_sensitive(once));
        auto receipt = reply("workspace_context_review");
        for (auto *key : {"packet_id", "conversation", "digest"})
            json_object_set_string_member(receipt.get(), key, field(begin, key).c_str());
        json_object_set_string_member(receipt.get(), "review_id", "receipt");
        json_object_set_int_member(receipt.get(), "revision", 3);
        json_object_set_int_member(receipt.get(), "material_count", 1);
        json_object_set_int_member(receipt.get(), "text_bytes", string("目标Testpassed").size());
        channel->receive(receipt.get());
        assert(sent.size() == initial + 3 && gtk_widget_is_sensitive(once));
        changed = stale;
        click(page, "Send once");
        g_signal_emit_by_name(once, "clicked");
        until([&] { return sent.size() > initial + 3; });
        channel->receive(receipt.get());
        g_signal_emit_by_name(once, "clicked");
        assert(sent.size() == initial + 4 && checks == previous + 3 && !gtk_widget_get_mapped(once));
        auto result = sent.back();
        assert(scope.matches(result.get()) && field(result, "packet_id") == id);
        if (stale) {
            assert(field(result, "type") == "workspace_context_cancel");
            assert(gtk_widget_get_mapped(find(page, "Workspace…")));
        } else {
            assert(field(result, "type") == "dialogue_start_workspace" &&
                   field(result, "text") == "What changed?");
            for (auto *key : {"review_id", "digest"})
                assert(field(result, key) == field(receipt, key));
            assert(gtk_notebook_get_current_page(book) == 0);
        }
    }
    channel->invalidate();
    gtk_window_destroy(GTK_WINDOW(parent));
}
} // namespace

// Link-time substitute for the read-only Workspace host. Runs on GTask workers.
string temper::workspace::request(const string &command, const atomic_bool &cancelled) {
    assert(!cancelled);
    g_autoptr(JsonNode) node = json_from_string(command.c_str(), nullptr);
    auto *o = json_node_get_object(node);
    assert(json_object_get_size(o) == 1);
    string body;
    if (json_object_has_member(o, "ReadMission"))
        body =
            R"({"Mission":{"mission":{"id":"alpha","revision":7,"repositories":[{"tasks":[{"conversation":)" +
            cid + R"(,"task_id":")" + scope.task_id + R"(","run_id":"local-run","source_sequence":1}]}]}}})";
    else if (json_object_has_member(o, "InspectNative"))
        body = R"({"Native":{"control":null,"snapshot":{"id":)" + cid +
               R"(,"namespace":"test","incarnation":"local-run",)"
               R"("ownership_locked":false,"sequence":2,"task":{"id":")" +
               scope.task_id + R"(","repo_root":"/fixture/project","status":"completed"}}}})";
    else {
        if (json_object_has_member(o, "ReadReviewedContext"))
            ++checks;
        else
            assert(json_object_has_member(o, "ReadContext"));
        body = R"({"Context":{"context":)" + packet + "}}";
        if (changed)
            body.replace(body.find("passed"), 6, "failed");
    }
    return R"({"Reply":{"Ok":)" + body + "}}";
}

int main() {
    g_autofree char *dir = g_dir_make_tmp("temper-workspace-review-XXXXXX", nullptr);
    if (!dir || !g_setenv("XDG_DATA_HOME", dir, true))
        return 1;
    if (gtk_init_check())
        exercise();
    std::filesystem::remove_all(dir);
}
