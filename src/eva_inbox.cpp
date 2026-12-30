#include "eva_inbox.hpp"
#include "eva_channel.hpp"
#include "ui.hpp"
#include <algorithm>
#include <deque>
#include <map>
#include <set>
#include <string_view>

namespace temper {
namespace {
using namespace std;
using namespace ui;
JsonNode *member(JsonObject *o, const char *name) {
    return o ? json_object_get_member(o, name) : nullptr;
}
JsonObject *object(JsonNode *n) {
    return n && JSON_NODE_HOLDS_OBJECT(n) ? json_node_get_object(n) : nullptr;
}
string field(JsonObject *o, const char *key) {
    auto *n = member(o, key);
    return n && json_node_get_value_type(n) == G_TYPE_STRING ? json_node_get_string(n) : "";
}
bool absent(JsonObject *o, const char *name) {
    auto *n = member(o, name);
    return !n || JSON_NODE_HOLDS_NULL(n);
}
bool number(JsonObject *o, const char *name, gint64 min = 0) {
    auto *n = member(o, name);
    return n && json_node_get_value_type(n) == G_TYPE_INT64 && json_node_get_int(n) >= min;
}
bool token(string_view s, size_t max = 128) {
    return !s.empty() && s.size() <= max && ranges::all_of(s, [](unsigned char c) {
        return g_ascii_isalnum(c) || c == '_' || c == '-' || c == '.' || c == ':';
    });
}
bool task_ref(string_view s) {
    return s.starts_with("task:") && token(s.substr(5));
}
bool body(string_view s, size_t max) {
    if (s.empty() || s.size() > max || !g_utf8_validate(s.data(), s.size(), nullptr))
        return false;
    bool visible = false;
    for (auto *p = s.data(); p < s.data() + s.size(); p = g_utf8_next_char(p)) {
        auto c = g_utf8_get_char(p);
        if ((g_unichar_iscntrl(c) && c != '\n') || c == 0x61c || c == 0x200e || c == 0x200f ||
            (c >= 0x2028 && c <= 0x202e) || (c >= 0x2066 && c <= 0x2069))
            return false;
        visible |= !g_unichar_isspace(c);
    }
    return visible;
}

bool strings(JsonObject *o, const char *key, bool statuses = false) {
    auto *n = member(o, key);
    if (!n || !JSON_NODE_HOLDS_ARRAY(n))
        return false;
    auto *array = json_node_get_array(n);
    auto count = json_array_get_length(array);
    if (statuses ? (!count || count > 3) : count > 8)
        return false;
    for (unsigned i = 0; i < count; ++i) {
        auto *value = json_array_get_element(array, i);
        if (json_node_get_value_type(value) != G_TYPE_STRING)
            return false;
        string_view s = json_node_get_string(value);
        if (statuses ? (s != "failed" && s != "needs_review" && s != "succeeded") : !token(s, 192))
            return false;
    }
    return true;
}
string exact(JsonObject *object) {
    g_autoptr(JsonNode) node = json_node_new(JSON_NODE_OBJECT);
    json_node_set_object(node, object);
    return take(json_to_string(node, true));
}

enum class Kind { notice, proposal, goal };
enum class Approval { none, memory, draft };
struct Item {
    Kind kind;
    string id, title, detail, digest;
    Approval approval = Approval::none;
    EvaSuggestionPtr suggestion{};
};
using Record = shared_ptr<const Item>;
using Entries = deque<Record>;

Record notice(const EvaContext &ctx, JsonObject *o) {
    if (!o || !ctx.matches(o) || json_object_get_size(o) != 8)
        return {};
    auto id = field(o, "notice_id"), task = field(o, "task_ref"), text = field(o, "text"),
         why = field(o, "explanation");
    // Project, terminal-host and plan-validation notices require optional
    // features beyond the base cognition_notice_v1 contract.
    if (!token(id) || !token(field(o, "mode")) || !task_ref(task) || !body(text, 2048) || !body(why, 512) ||
        !strings(o, "evidence_refs") || (!absent(o, "offer") && !body(field(o, "offer"), 768)))
        return {};
    auto *refs = json_object_get_array_member(o, "evidence_refs");
    string detail = text;
    if (!absent(o, "offer"))
        detail += "\n\nOffer (no action taken)\n" + field(o, "offer");
    detail += "\n\nWhy you received this\n" + why;
    for (unsigned i = 0; i < json_array_get_length(refs); ++i) {
        string ref = json_array_get_string_element(refs, i);
        if (ref.starts_with("evt:plan-validation:"))
            return {};
        detail += (i ? "\n" : "\n\nEvidence\n") + ref;
    }
    return make_shared<Item>(Item{Kind::notice, id, task, detail, {}});
}

bool watch(JsonObject *o) {
    return task_ref(field(o, "task_ref")) && strings(o, "notify_on", true) && number(o, "expires_at_ms");
}
Record goal(JsonObject *o) {
    if (!o || json_object_get_size(o) != 5 || !token(field(o, "goal_id")) || !watch(o))
        return {};
    auto origin = field(o, "origin");
    if (origin != "explicit" && origin != "approved_suggestion")
        return {};
    string detail =
        "Eva will report a matching task outcome once. Stopping the watch leaves the task running.\n\n" +
        exact(o);
    return make_shared<Item>(Item{Kind::goal, field(o, "goal_id"), field(o, "task_ref"), detail, {}});
}
bool remember(const EvaContext &ctx, JsonObject *change) {
    auto *scope = object(member(change, "scope"));
    if (!scope || json_object_get_size(change) != 7)
        return false;
    auto type = field(scope, "kind");
    bool global = type == "global" && json_object_get_size(scope) == 1;
    bool project = type == "project" && json_object_get_size(scope) == 2 && !ctx.project_id.empty() &&
                   field(scope, "id") == ctx.project_id;
    auto kind = field(change, "memory_kind");
    return (global || project) && token(field(change, "key")) && body(field(change, "value"), 1024) &&
           (kind == "note" || kind == "preference" || kind == "project_knowledge" || kind == "experience" ||
            kind == "procedure") &&
           (absent(change, "supersedes") || number(change, "supersedes", 1)) &&
           strings(change, "source_refs");
}
// Match the draft composer's text limits. The coordinator supplies a title
// and goal only, never a command.
bool draft_field(const string &s, size_t limit, bool multiline) {
    if (!body(s, limit))
        return false;
    for (auto *p = s.c_str(); *p; p = g_utf8_next_char(p)) {
        auto c = g_utf8_get_char(p);
        if (multiline && c == '\n')
            continue;
        if (!g_unichar_isprint(c) || g_unichar_type(c) == G_UNICODE_FORMAT)
            return false;
    }
    return true;
}

Record proposal(const EvaContext &ctx, JsonObject *o) {
    if (!o || !ctx.matches(o) || json_object_get_size(o) != 5)
        return {};
    auto id = field(o, "proposal_id"), digest = field(o, "digest");
    if (!token(id) || digest.size() != 64 || digest.find_first_not_of("0123456789abcdef") != string::npos ||
        !body(field(o, "explanation"), 512))
        return {};
    auto *change = object(member(o, "change"));
    auto type = field(change, "kind");
    string title, prefix;
    EvaSuggestionPtr suggestion;
    Approval approval = Approval::none;
    if (type == "remember" && remember(ctx, change)) {
        title = "Memory · " + field(change, "key");
        prefix = "Approval saves this exact memory change.";
        approval = Approval::memory;
    } else if (type == "watch_task" && json_object_get_size(change) == 4 && watch(change)) {
        title = "Watch · " + field(change, "task_ref");
        prefix = "Read only. You can decline this watch proposal.";
    } else if (type == "agent_task" && json_object_get_size(change) == 3 &&
               draft_field(field(change, "goal"), 4096, true) &&
               draft_field(field(change, "title"), 256, false)) {
        title = "Agent task · " + field(change, "title");
        if (token(ctx.project_id)) {
            approval = Approval::draft;
            prefix = "Approval opens the draft composer for project " + ctx.project_id +
                     ". No task is created or run. You must enter the local command yourself and choose "
                     "Create draft. The queue requires separate review and start actions.";
            // Repair suggestions already have a source. Prepared plan nodes
            // are private to the plan that requested them.
            if (!id.starts_with("repair-") && !id.starts_with("plan-node-") && token(ctx.host_id) &&
                token(ctx.pane_id) && (ctx.task_id.empty() || token(ctx.task_id)))
                suggestion = make_shared<const EvaSuggestion>(id, digest, field(change, "title"),
                                                              field(change, "goal"), field(o, "explanation"));
        } else
            prefix = "Read only. Opening a task draft requires a project assigned to this pane.";
    } else
        return {};
    return make_shared<Item>(
        Item{Kind::proposal, id, title, prefix + "\n\n" + exact(o), digest, approval, std::move(suggestion)});
}

bool contains(const Entries &entries, const string &id) {
    return ranges::any_of(entries, [&](const auto &item) { return item->id == id; });
}
struct View;
struct Board {
    Entries notices, proposals, goals;
    deque<string> displayed, retired;
    // Binding an ordinary proposal guards its ID on this connection even
    // when the request times out or fails. Never recycle a consumed ID.
    set<string> guarded;
    weak_ptr<View> view;
    string status, pending_goal, pending_proposal;

    Record current(const EvaSuggestionPtr &suggestion) const {
        if (!suggestion || pending_proposal == suggestion->id)
            return {};
        auto it = ranges::find(proposals, suggestion, &Item::suggestion);
        return it == proposals.end() ? Record{} : *it;
    }
    bool protected_task(const Record &item) const { return item->suggestion && guarded.contains(item->id); }
    bool read(const string &id) const { return ranges::find(displayed, id) != displayed.end(); }
    void track(deque<string> &queue, const string &id) {
        if (queue.size() >= 32)
            queue.pop_front();
        queue.push_back(id);
    }
    bool add(Entries &records, Record item) {
        if (!item || contains(records, item->id) || ranges::find(retired, item->id) != retired.end() ||
            (item->kind == Kind::proposal && guarded.contains(item->id)))
            return false;
        if (records.size() >= 4) {
            auto oldest = ranges::find_if_not(records, [this](auto &row) { return protected_task(row); });
            records.erase(oldest == records.end() ? records.begin() : oldest);
        }
        records.push_back(std::move(item));
        return true;
    }
    void retire(Entries &records, const string &id) {
        erase_if(records, [&](auto &r) { return r->id == id; });
        track(retired, id);
    }
    bool has(const Record &item) const {
        if (!item)
            return false;
        auto &rows = item->kind == Kind::notice ? notices : item->kind == Kind::goal ? goals : proposals;
        return ranges::find(rows, item) != rows.end();
    }
    bool observe(const EvaContext &ctx, JsonObject *msg, const string &type) {
        if (type == "cognition_notice")
            return add(notices, notice(ctx, object(member(msg, "notice"))));
        if (type == "cognition_proposal")
            return add(proposals, proposal(ctx, object(member(msg, "proposal"))));
        if (type == "cognition_notice_withdrawn") {
            notices.clear();
            proposals.clear();
            goals.clear();
            pending_goal.clear();
            pending_proposal.clear();
            status = "Eva withdrew the displayed information.";
            return true;
        }
        if (type == "cognition_notice_revoked") {
            auto id = field(msg, "notice_id");
            if (!token(id) || !contains(notices, id))
                return false;
            retire(notices, id);
            return true;
        }
        if (type == "goals" && ctx.matches(msg)) {
            auto *node = member(msg, "goals");
            if (!node || !JSON_NODE_HOLDS_ARRAY(node))
                return false;
            Entries page;
            auto *rows = json_node_get_array(node);
            for (unsigned i = 0; i < min(32u, json_array_get_length(rows)); ++i) {
                auto g = goal(object(json_array_get_element(rows, i)));
                if (g && !contains(page, g->id))
                    page.push_back(std::move(g));
            }
            goals = std::move(page);
            status = to_string(goals.size()) + " active goals";
            return true;
        }
        if (type == "cognition_proposal_result") {
            auto id = field(msg, "proposal_id"), result = field(msg, "status");
            if (!token(result))
                return false;
            if (!absent(msg, "proposal_id")) {
                if (!token(id) || (pending_proposal != id && !contains(proposals, id)))
                    return false;
                // Late generic approval results cannot decide a plan binding.
                if (guarded.contains(id) && pending_proposal != id && result != "declined" &&
                    result != "proposal_stale")
                    return false;
                retire(proposals, id);
                if (pending_proposal == id)
                    pending_proposal.clear();
            } else if (!pending_goal.empty()) {
                if (result == "goal_cancelled" || result == "goal_not_active")
                    erase_if(goals, [&](auto &g) { return g->id == pending_goal; });
                pending_goal.clear();
            } else
                return false;
            status = "Coordinator result · " + result;
            return true;
        }
        return false;
    }
};

// UI-thread only. A weak key prevents a closed channel from being revived
// by address reuse. Remove expired entries even when no new window opens.
using Boards = map<weak_ptr<EvaChannel>, shared_ptr<Board>, owner_less<weak_ptr<EvaChannel>>>;
Boards boards;
bool prune() {
    erase_if(boards, [](const auto &row) {
        auto channel = row.first.lock();
        return !channel || !channel->active();
    });
    return boards.empty();
}
shared_ptr<Board> board_for(const shared_ptr<EvaChannel> &channel, bool create) {
    if (!channel || !channel->active())
        return {};
    auto found = boards.find(channel);
    if (found != boards.end())
        return found->second;
    if (!create)
        return {};
    if (boards.empty())
        g_timeout_add_seconds(
            2, +[](gpointer) -> gboolean { return prune() ? G_SOURCE_REMOVE : G_SOURCE_CONTINUE; }, nullptr);
    return boards.emplace(channel, make_shared<Board>()).first->second;
}

JsonObject *request(const char *type, const char *key = nullptr, const string &id = {}) {
    auto *body = json_object_new();
    json_object_set_string_member(body, "type", type);
    if (key)
        json_object_set_string_member(body, key, id.c_str());
    return body;
}

struct View : enable_shared_from_this<View> {
    weak_ptr<EvaChannel> owner;
    shared_ptr<Board> board;
    Record selected;
    GtkWindow *window;
    GtkWidget *list, *heading, *preview, *actions, *footer;
    bool closed = false, painted = false;
    unsigned sequence = 0;

    bool active(const Record &item) const {
        auto channel = owner.lock();
        return !closed && channel && channel->active() && selected == item && board->has(item);
    }
    void set_text(const string &text) {
        auto *view = GTK_TEXT_VIEW(preview);
        auto *buffer = gtk_text_view_get_buffer(view);
        gtk_text_buffer_set_text(buffer, text.c_str(), -1);
        GtkTextIter first;
        gtk_text_buffer_get_start_iter(buffer, &first);
        gtk_text_buffer_place_cursor(buffer, &first);
        gtk_text_view_scroll_to_iter(view, &first, 0, false, 0, 0);
    }
    void refresh() {
        if (closed)
            return;
        clear(list);
        auto section = [&](const char *name, const Entries &entries) {
            add(list, label(string(name) + " · " + to_string(entries.size()), "caption"));
            for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
                Record item = *it;
                auto *b = add(
                    list,
                    button("", [self = shared_from_this(), item] { self->show(item); }, item->title.c_str()));
                bool unread = item->kind == Kind::notice && !board->read(item->id);
                auto *title = label((unread ? "●  " : "") + item->title);
                gtk_label_set_max_width_chars(GTK_LABEL(title), 30);
                gtk_button_set_child(GTK_BUTTON(b), title);
                styled(b, item == selected ? "suggested-action" : "flat");
            }
        };
        section("Notices", board->notices);
        section("Proposals", board->proposals);
        section("Current goals", board->goals);
        gtk_label_set_text(GTK_LABEL(footer), board->status.c_str());
        if (!board->has(selected)) {
            selected.reset();
            gtk_label_set_text(GTK_LABEL(heading), "Eva inbox");
            set_text("Choose an item to read it. Refresh goals to list watches for this pane.");
            clear(actions);
        }
        gtk_widget_set_sensitive(
            actions, painted && selected && (selected->kind != Kind::goal || board->pending_goal.empty()) &&
                         (selected->kind != Kind::proposal || board->pending_proposal.empty()));
    }
    void displayed(const Record &item) {
        auto channel = owner.lock();
        if (!channel || !active(item))
            return;
        if (item->kind == Kind::notice && !board->read(item->id)) {
            if (channel->send(request("cognition_notice_displayed", "notice_id", item->id)))
                board->track(board->displayed, item->id);
            else
                board->status = "Could not acknowledge this notice. Select it to retry.";
        }
        painted = true;
        refresh();
    }
    void show(const Record &item) {
        if (closed || !board->has(item))
            return;
        selected = item;
        painted = false;
        gtk_label_set_text(GTK_LABEL(heading), item->title.c_str());
        bool guarded = board->protected_task(item);
        set_text(guarded ? "Review this suggestion in Project plans or decline it here.\n\n" + item->detail
                         : item->detail);
        clear(actions);
        auto action = [&](const char *title, bool approve = false) {
            add(actions,
                button(title, [self = shared_from_this(), item, approve] { self->apply(item, approve); }));
        };
        if (item->kind == Kind::notice)
            action("Dismiss notice");
        if (item->kind == Kind::goal)
            action("Stop watching");
        if (item->kind == Kind::proposal) {
            action("Decline");
            if (item->approval == Approval::memory)
                action("Approve this memory", true);
            else if (item->approval == Approval::draft && !guarded)
                action("Approve and open draft composer", true);
        }
        refresh();
        // Require a mapped, allocated frame with this exact item still shown.
        // An item withdrawn or replaced before paint is never acknowledged.
        struct Tick {
            weak_ptr<View> view;
            Record item;
            unsigned sequence;
            bool drawn = false;
        };
        gtk_widget_add_tick_callback(
            preview,
            +[](GtkWidget *w, GdkFrameClock *, gpointer data) -> gboolean {
                auto &t = *static_cast<Tick *>(data);
                auto v = t.view.lock();
                if (!v || t.sequence != v->sequence || !v->active(t.item))
                    return G_SOURCE_REMOVE;
                if (!gtk_widget_get_mapped(w) || gtk_widget_get_width(w) < 1 || gtk_widget_get_height(w) < 1)
                    return G_SOURCE_CONTINUE;
                if (!t.drawn) {
                    t.drawn = true;
                    return G_SOURCE_CONTINUE;
                }
                v->displayed(t.item);
                return G_SOURCE_REMOVE;
            },
            new Tick{weak_from_this(), item, ++sequence}, [](gpointer p) { delete static_cast<Tick *>(p); });
    }
    void apply(const Record &item, bool approve) {
        auto channel = owner.lock();
        if (!channel || !active(item) || !painted || (approve && item->approval == Approval::none))
            return;
        if (approve && item->approval == Approval::draft &&
            (!token(channel->context().project_id) || board->protected_task(item)))
            return;
        JsonObject *body = nullptr;
        if (item->kind == Kind::notice) {
            body = request("cognition_notice_dismissed", "notice_id", item->id);
        } else if (item->kind == Kind::goal) {
            if (!board->pending_goal.empty())
                return;
            body = request("goal_cancel", "goal_id", item->id);
            board->pending_goal = item->id;
        } else {
            if (!board->pending_proposal.empty())
                return;
            body = request(approve ? "cognition_proposal_approve" : "cognition_proposal_decline",
                           "proposal_id", item->id);
            if (approve) {
                json_object_set_object_member(body, "context", channel->context().encode());
                json_object_set_string_member(body, "digest", item->digest.c_str());
            }
            board->pending_proposal = item->id;
        }
        board->status = item->kind == Kind::notice ? "Notice dismissed." : "Waiting for the coordinator…";
        if (!channel->send(body)) {
            if (item->kind == Kind::goal)
                board->pending_goal.clear();
            if (item->kind == Kind::proposal)
                board->pending_proposal.clear();
            board->status = "Could not send this request.";
        } else if (board->has(item) && item->kind != Kind::goal) {
            board->retire(item->kind == Kind::notice ? board->notices : board->proposals, item->id);
        }
        refresh();
    }
    void goals() {
        auto channel = owner.lock();
        if (!channel || closed)
            return;
        auto *body = request("goal_list");
        json_object_set_object_member(body, "context", channel->context().encode());
        board->status = "Refreshing goals…";
        if (!channel->send(body))
            board->status = "Could not request goals.";
        refresh();
    }
};
} // namespace

vector<EvaSuggestionPtr> eva_suggestions(const shared_ptr<EvaChannel> &channel) {
    vector<EvaSuggestionPtr> result;
    if (auto board = board_for(channel, false))
        for (const auto &row : board->proposals)
            if (row->suggestion && row->id != board->pending_proposal)
                result.push_back(row->suggestion);
    return result;
}

bool eva_guard_suggestion(const shared_ptr<EvaChannel> &channel, const EvaSuggestionPtr &suggestion) {
    auto board = board_for(channel, false);
    if (!board)
        return false;
    auto item = board->current(suggestion);
    if (!item)
        return false;
    if (board->protected_task(item))
        return true;
    // Bound memory without dropping old guards and making replay possible.
    if (board->guarded.size() >= 1024)
        return false;
    board->guarded.insert(item->id);
    if (auto view = board->view.lock(); view && view->selected == item)
        view->show(item);
    return true;
}

bool eva_consume_suggestion(const shared_ptr<EvaChannel> &channel, const EvaSuggestionPtr &suggestion) {
    auto board = board_for(channel, false);
    if (!board || !board->current(suggestion) || !board->guarded.contains(suggestion->id))
        return false;
    board->retire(board->proposals, suggestion->id);
    if (auto view = board->view.lock())
        view->refresh();
    return true;
}

void eva_inbox_observe(const shared_ptr<EvaChannel> &channel, JsonObject *message) {
    if (!channel || !channel->active() || !message)
        return;
    auto type = field(message, "type");
    if (type != "goals" && !type.starts_with("cognition_"))
        return;
    if (member(message, "context") && !channel->context().matches(message))
        return;
    auto board = board_for(channel, true);
    if (board->observe(channel->context(), message, type))
        if (auto view = board->view.lock())
            view->refresh();
}
size_t eva_inbox_count(const shared_ptr<EvaChannel> &channel) {
    auto board = board_for(channel, false);
    if (!board)
        return 0;
    return board->proposals.size() +
           ranges::count_if(board->notices, [&](auto &item) { return !board->read(item->id); });
}

void eva_inbox(GtkWindow *parent, shared_ptr<EvaChannel> channel) {
    auto board = board_for(channel, true);
    if (!board)
        return;
    if (auto view = board->view.lock(); view && !view->closed) {
        gtk_window_present(view->window);
        return;
    }
    auto v = make_shared<View>();
    v->owner = channel;
    v->board = board;
    board->view = v;
    auto *root = pad(column(10), 14);
    v->window = dialog(parent, "Eva needs you", 780, 495, root);
    auto *bar = add(root, row());
    add(bar, expand(label("Shared Eva  ·  " + channel->context().pane_id, "title-3")));
    add(bar, button("Refresh goals", [v] { v->goals(); }));
    auto *split = add(root, expand(gtk_paned_new(GTK_ORIENTATION_HORIZONTAL), true));
    v->list = column(6);
    gtk_paned_set_start_child(GTK_PANED(split), scroll(v->list));
    gtk_paned_set_position(GTK_PANED(split), 230);
    auto *right = pad(column(10), 6);
    v->heading = add(right, label("Eva inbox", "title-3"));
    v->preview = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(v->preview), false);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(v->preview), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(v->preview), 12);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(v->preview), 12);
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(v->preview), 12);
    add(right, scroll(v->preview));
    v->actions = add(right, row());
    gtk_paned_set_end_child(GTK_PANED(split), right);
    v->footer = add(root, label("", "dim-label"));
    connect(GTK_WIDGET(v->window), "unmap", [v] { v->closed = true; });
    channel->listen(v->window, {});
    v->refresh();
    gtk_window_present(v->window);
}
} // namespace temper
