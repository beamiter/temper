#include "eva_handoff.hpp"
#include "tasks.hpp"
#include "ui.hpp"
#include <algorithm>
#include <deque>
#include <set>

namespace temper {
namespace {
using namespace std;
using namespace ui;

string field(JsonObject *o, const char *name) {
    auto *node = o ? json_object_get_member(o, name) : nullptr;
    if (!node || json_node_get_value_type(node) != G_TYPE_STRING)
        return {};
    return json_node_get_string(node);
}
bool valid_id(const string &s) {
    return !s.empty() && s.size() <= 128 && ranges::all_of(s, [](unsigned char c) {
        return g_ascii_isalnum(c) || c == '-' || c == '_' || c == '.' || c == ':';
    });
}
bool visible_text(const string &s, size_t limit, bool multiline = false) {
    if (s.empty() || s.size() > limit || !g_utf8_validate(s.data(), s.size(), nullptr))
        return false;
    bool content = false;
    for (auto p = s.c_str(); *p; p = g_utf8_next_char(p)) {
        auto c = g_utf8_get_char(p);
        if (multiline && c == '\n')
            continue;
        if (!g_unichar_isprint(c) || g_unichar_type(c) == G_UNICODE_FORMAT || c == 0x2028 || c == 0x2029)
            return false;
        content |= !g_unichar_isspace(c);
    }
    return content;
}

// Window-local duplicate suppression. Keep just operation IDs after closing,
// never titles, goals, authored commands or output.
struct Board {
    bool composing = false;
    set<string> seen;
    deque<string> finished;
    void settle(const string &operation) {
        finished.push_back(operation);
        if (finished.size() > 64) {
            seen.erase(finished.front());
            finished.pop_front();
        }
    }
};
shared_ptr<Board> board(GtkWindow *window) {
    constexpr auto key = "temper-eva-handoffs";
    auto *holder = static_cast<shared_ptr<Board> *>(g_object_get_data(G_OBJECT(window), key));
    if (!holder) {
        holder = new shared_ptr<Board>(make_shared<Board>());
        g_object_set_data_full(G_OBJECT(window), key, holder,
                               [](gpointer p) { delete static_cast<shared_ptr<Board> *>(p); });
    }
    return *holder;
}

const char *state(TaskPhase phase) {
    switch (phase) {
    case TaskPhase::Draft:
        return "waiting_for_approval";
    case TaskPhase::Ready:
        return "waiting_for_human";
    case TaskPhase::Running:
    case TaskPhase::Checking:
        return "working";
    case TaskPhase::Passed:
        return "completed";
    case TaskPhase::Failed:
        return "failed";
    case TaskPhase::Skipped:
    case TaskPhase::Stopped:
        return "cancelled";
    }
    return nullptr;
}
const char *validation(TaskCheck check) {
    switch (check) {
    case TaskCheck::NotRun:
        return "not_run";
    case TaskCheck::Running:
        return "running";
    case TaskCheck::Passed:
        return "passed";
    case TaskCheck::Failed:
        return "failed";
    case TaskCheck::Cancelled:
        return "cancelled";
    case TaskCheck::Inconclusive:
        return "inconclusive";
    }
    return nullptr;
}

struct Link {
    shared_ptr<Board> owner;
    weak_ptr<EvaChannel> source;
    string operation, task;
    bool linked = false, settled = false;
    bool receipt(const char *outcome, const char *reason = nullptr) {
        auto channel = source.lock();
        if (!channel || !channel->active())
            return false;
        auto *body = json_object_new(), *result = json_object_new();
        json_object_set_string_member(body, "type", "agent_handoff_receipt");
        json_object_set_string_member(body, "operation_id", operation.c_str());
        json_object_set_object_member(body, "outcome", result);
        json_object_set_string_member(result, "outcome", outcome);
        if (reason)
            json_object_set_string_member(result, "reason", reason);
        if (!task.empty())
            json_object_set_string_member(result, "agent_task_id", task.c_str());
        return channel->send(body);
    }
    void unavailable(const char *reason) {
        receipt("unavailable", reason);
        owner->settle(operation);
    }
    void update(TaskPhase phase, TaskCheck check) {
        if (settled || task.empty())
            return;
        if (phase == TaskPhase::Passed || phase == TaskPhase::Failed || phase == TaskPhase::Skipped ||
            phase == TaskPhase::Stopped) {
            settled = true;
            owner->settle(operation);
        }
        auto channel = source.lock();
        if (!linked || !channel || !channel->active())
            return;
        auto *body = json_object_new();
        json_object_set_string_member(body, "type", "agent_task_status");
        json_object_set_string_member(body, "operation_id", operation.c_str());
        json_object_set_string_member(body, "agent_task_id", task.c_str());
        json_object_set_string_member(body, "state", state(phase));
        json_object_set_string_member(body, "validation", validation(check));
        channel->send(body);
    }
};
} // namespace

void eva_handoff(GtkWindow *parent, const shared_ptr<EvaChannel> &channel, JsonObject *message,
                 const string &cwd) {
    if (!parent || !channel || !channel->active() || field(message, "type") != "agent_handoff")
        return;
    auto *node = json_object_get_member(message, "handoff");
    if (!node || !JSON_NODE_HOLDS_OBJECT(node))
        return;
    auto *handoff = json_node_get_object(node);
    auto id = field(handoff, "operation_id");
    if (!valid_id(id) || !channel->context().matches(handoff))
        return;
    auto owner = board(parent);
    if (!owner->seen.insert(id).second)
        return;
    auto link = make_shared<Link>();
    link->owner = owner;
    link->source = channel;
    link->operation = id;
    const auto title = field(handoff, "title"), goal = field(handoff, "goal");
    if (json_object_get_size(handoff) != 4 || !visible_text(title, 256) || !visible_text(goal, 4096, true))
        return link->unavailable("invalid_handoff");
    if (!valid_id(channel->context().project_id) || !visible_text(cwd, 16384) || !cwd.starts_with('/') ||
        !g_file_test(cwd.c_str(), G_FILE_TEST_IS_DIR))
        return link->unavailable("project_unavailable");
    if (owner->composing || owner->seen.size() - owner->finished.size() > 32)
        return link->unavailable("composer_busy");

    owner->composing = true;
    auto *body = pad(column(10), 16);
    auto *window = dialog(parent, "Shared Eva · Review task", 650, 490, body);
    auto *viewer = gtk_text_view_new();
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(viewer), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_editable(GTK_TEXT_VIEW(viewer), false);
    string review = "Project\n" + channel->context().project_id + "\n\nDirectory\n" + cwd + "\n\nTitle\n" +
                    title + "\n\nGoal\n" + goal;
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(viewer)), review.c_str(), -1);
    add(body, scroll(viewer));
    auto *info = add(
        body, label("Type the local command yourself. The queue will require review and a separate start. "
                    "Shared Eva receives task and validation status only.",
                    "muted"));
    gtk_label_set_ellipsize(GTK_LABEL(info), PANGO_ELLIPSIZE_NONE);
    gtk_label_set_wrap(GTK_LABEL(info), true);
    gtk_label_set_max_width_chars(GTK_LABEL(info), 70);
    auto entry = [body](const char *hint) {
        auto *field = add(body, gtk_entry_new());
        gtk_entry_set_placeholder_text(GTK_ENTRY(field), hint);
        return field;
    };
    auto *name = entry("Local task name");
    gtk_editable_set_text(GTK_EDITABLE(name), title.c_str());
    auto *command = entry("Local shell command");
    auto *check = entry("Verification command after success (optional)");
    auto *status = add(body, label("", "bad"));
    auto *actions = add(body, row());
    add(actions, button("Cancel", [window] { gtk_window_destroy(window); }));
    auto *create = add(
        actions, button("Create draft", [=] {
            if (!channel->active() || !link->task.empty() || !owner->composing)
                return;
            TaskDraft draft{gtk_editable_get_text(GTK_EDITABLE(name)),
                            gtk_editable_get_text(GTK_EDITABLE(command)),
                            gtk_editable_get_text(GTK_EDITABLE(check))};
            if (!valid_draft(draft)) {
                gtk_label_set_text(GTK_LABEL(status),
                                   "Use a 1–120 character name and one-line commands without controls.");
                return;
            }
            if (!queue_task_draft(
                    parent, cwd, std::move(draft),
                    [link](TaskPhase phase, TaskCheck validation) { link->update(phase, validation); },
                    channel)) {
                gtk_label_set_text(GTK_LABEL(status), "Could not create a local draft. Check the directory.");
                return;
            }
            link->task = take(g_uuid_string_random());
            link->linked = link->receipt("task_created");
            link->update(TaskPhase::Draft, TaskCheck::NotRun);
            gtk_window_destroy(window);
        }));
    auto validate = [=] {
        gtk_widget_set_sensitive(create, valid_draft({gtk_editable_get_text(GTK_EDITABLE(name)),
                                                      gtk_editable_get_text(GTK_EDITABLE(command)),
                                                      gtk_editable_get_text(GTK_EDITABLE(check))}));
        bool too_long = g_utf8_strlen(gtk_editable_get_text(GTK_EDITABLE(name)), -1) > 120;
        gtk_label_set_text(GTK_LABEL(status),
                           too_long ? "Shorten the local task name to 120 characters." : "");
    };
    for (auto *input : {name, command, check})
        connect(input, "changed", validate);
    validate();
    connect(GTK_WIDGET(window), "unrealize", [link] {
        link->owner->composing = false;
        if (link->task.empty()) {
            link->receipt("composer_closed");
            link->owner->settle(link->operation);
        }
    });
    channel->listen(window, [](JsonObject *) {});
    gtk_window_present(window);
    gtk_widget_grab_focus(command);
    link->receipt("composer_opened");
}
} // namespace temper
