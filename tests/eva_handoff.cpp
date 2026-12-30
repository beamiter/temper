#include "eva_handoff.hpp"
#include <cassert>
#include <filesystem>
#include <string>
#include <vector>

using namespace std;
using namespace temper;

namespace {
const EvaContext origin{"window", "pane", "private-project", 7};
const string title = "Fixture title";
const string goal = "Review only\nprintf injected > injected";

struct Event {
    string op, outcome, task, state, validation;
};
string text(JsonObject *o, const char *key) {
    return json_object_has_member(o, key) ? json_object_get_string_member(o, key) : "";
}
Event parse(JsonObject *o) {
    Event result;
    result.op = text(o, "operation_id");
    if (text(o, "type") == "agent_handoff_receipt") {
        assert(json_object_get_size(o) == 3);
        auto *r = json_object_get_object_member(o, "outcome");
        result.outcome = text(r, "outcome");
        result.task = text(r, "agent_task_id");
        if (result.outcome == "unavailable")
            assert(!text(r, "reason").empty());
        assert(json_object_get_size(r) ==
               (result.outcome == "unavailable" || !result.task.empty() ? 2u : 1u));
    } else {
        assert(text(o, "type") == "agent_task_status" && json_object_get_size(o) == 5);
        result.task = text(o, "agent_task_id");
        result.state = text(o, "state");
        result.validation = text(o, "validation");
    }
    return result;
}

GtkWidget *dialog(GtkWindow *parent) {
    auto *list = gtk_window_get_toplevels();
    GtkWidget *result = nullptr;
    for (guint i = 0; i < g_list_model_get_n_items(list); ++i) {
        g_autoptr(GtkWindow) w = GTK_WINDOW(g_list_model_get_item(list, i));
        if (gtk_window_get_transient_for(w) == parent) {
            assert(!result);
            result = GTK_WIDGET(w);
        }
    }
    return result;
}
GtkWidget *find(GtkWidget *w, const char *name) {
    if ((GTK_IS_ENTRY(w) && g_strcmp0(name, gtk_entry_get_placeholder_text(GTK_ENTRY(w))) == 0) ||
        (GTK_IS_BUTTON(w) && g_strcmp0(name, gtk_button_get_label(GTK_BUTTON(w))) == 0) ||
        (GTK_IS_TEXT_VIEW(w) && !name))
        return w;
    for (auto *child = gtk_widget_get_first_child(w); child; child = gtk_widget_get_next_sibling(child))
        if (auto *found = find(child, name))
            return found;
    return nullptr;
}
void click(GtkWidget *w, const char *name) {
    auto *btn = find(w, name);
    assert(btn && gtk_widget_is_sensitive(btn));
    g_signal_emit_by_name(btn, "clicked");
}
} // namespace

int main() {
    if (!gtk_init_check())
        return 0;
    namespace fs = std::filesystem;
    auto *raw = g_dir_make_tmp("temper-handoff-XXXXXX", nullptr);
    assert(raw);
    fs::path root(raw);
    g_free(raw);

    auto *parent = GTK_WINDOW(gtk_window_new());
    vector<Event> events;
    auto channel = make_shared<EvaChannel>(origin, [&](JsonObject *o) {
        events.push_back(parse(o));
        return true;
    });
    auto deliver = [&](const string &op, const EvaContext &scope = origin, const string &name = title) {
        g_autoptr(JsonObject) msg = json_object_new();
        auto *h = json_object_new();
        json_object_set_string_member(msg, "type", "agent_handoff");
        json_object_set_object_member(msg, "handoff", h);
        json_object_set_object_member(h, "context", scope.encode());
        json_object_set_string_member(h, "operation_id", op.c_str());
        json_object_set_string_member(h, "title", name.c_str());
        json_object_set_string_member(h, "goal", goal.c_str());
        eva_handoff(parent, channel, msg, root.string());
    };
    auto stale = origin;
    --stale.revision;
    deliver("stale", stale);
    deliver("bad id");
    assert(events.empty() && !dialog(parent));
    deliver("invalid", origin, "bad\ntitle");
    assert(events.back().outcome == "unavailable" && !dialog(parent));

    deliver("decline");
    auto *w = dialog(parent);
    assert(w && events.back().outcome == "composer_opened");
    auto *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(find(w, nullptr)));
    GtkTextIter a, b;
    gtk_text_buffer_get_bounds(buffer, &a, &b);
    g_autofree auto *material = gtk_text_buffer_get_text(buffer, &a, &b, false);
    assert(string(material).find(title) != string::npos && string(material).find(goal) != string::npos);
    assert(string(material).find(origin.project_id) != string::npos);
    assert(!*gtk_editable_get_text(GTK_EDITABLE(find(w, "Local shell command"))));
    assert(!*gtk_editable_get_text(GTK_EDITABLE(find(w, "Verification command after success (optional)"))));
    assert(!gtk_widget_is_sensitive(find(w, "Create draft")));
    deliver("busy");
    assert(events.back().outcome == "unavailable" && dialog(parent) == w);
    click(w, "Cancel");
    assert(events.back().outcome == "composer_closed" && !dialog(parent));
    auto n = events.size();
    deliver("decline");
    assert(events.size() == n && !dialog(parent));

    auto create = [&](const string &op) {
        deliver(op);
        auto *composer = dialog(parent);
        assert(composer);
        gtk_editable_set_text(GTK_EDITABLE(find(composer, "Local shell command")), "printf reviewed > proof");
        gtk_editable_set_text(GTK_EDITABLE(find(composer, "Verification command after success (optional)")),
                              "test -f proof");
        click(composer, "Create draft");
        auto &receipt = events[events.size() - 2];
        assert(receipt.op == op && receipt.outcome == "task_created" &&
               g_uuid_string_is_valid(receipt.task.c_str()));
        assert(events.back().state == "waiting_for_approval" && events.back().validation == "not_run");
        assert(events.back().task == receipt.task);
        assert(!fs::exists(root / "proof"));
        return dialog(parent);
    };
    auto *queue = create("skip");
    auto skipped = events.back().task;
    click(queue, "Skip");
    assert(events.back().task == skipped && events.back().state == "cancelled");
    gtk_window_destroy(GTK_WINDOW(queue));

    queue = create("review");
    auto task = events.back().task;
    assert(task != skipped);
    click(queue, "Review");
    click(dialog(GTK_WINDOW(queue)), "Approve for queue");
    assert(events.back().state == "waiting_for_human" && !fs::exists(root / "proof"));
    // Only the manually entered, disposable fixture can run, after Start.
    click(queue, "Start queue");
    assert(events.back().state == "working" && events.back().validation == "not_run");
    auto deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
    while (events.back().state != "completed" && g_get_monotonic_time() < deadline) {
        g_main_context_iteration(nullptr, false);
        g_usleep(10000);
    }
    assert(events.back().state == "completed" && events.back().validation == "passed");
    assert(events[events.size() - 2].validation == "running");
    assert(events.back().task == task && fs::exists(root / "proof") && !fs::exists(root / "injected"));
    n = events.size();
    gtk_window_destroy(GTK_WINDOW(queue));
    assert(events.size() == n);

    deliver("detach");
    assert(dialog(parent));
    n = events.size();
    channel->invalidate();
    assert(!dialog(parent) && events.size() == n);
    gtk_window_destroy(parent);
    fs::remove_all(root);
}
