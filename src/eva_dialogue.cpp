#include "eva_dialogue.hpp"
#include "ui.hpp"
#include <algorithm>
#include <cstring>
#include <optional>
#include <string_view>

namespace temper {
namespace {
using namespace std;
using eva_dialogue_detail::Dialogue;
constexpr size_t text_limit = 8192;

JsonObject *request(const char *type, const string &turn = {}) {
    auto *body = json_object_new();
    json_object_set_string_member(body, "type", type);
    if (!turn.empty())
        json_object_set_string_member(body, "turn_id", turn.c_str());
    return body;
}
string field(JsonObject *o, const char *key) {
    auto *n = json_object_get_member(o, key);
    return n && json_node_get_value_type(n) == G_TYPE_STRING ? json_node_get_string(n) : "";
}
optional<uint64_t> number(JsonObject *o, const char *key) {
    auto *n = json_object_get_member(o, key);
    if (!n || json_node_get_value_type(n) != G_TYPE_INT64 || json_node_get_int(n) < 0)
        return {};
    return json_node_get_int(n);
}
bool absent(JsonObject *o, const char *key) {
    auto *n = json_object_get_member(o, key);
    return !n || JSON_NODE_HOLDS_NULL(n);
}
bool identifier(const string &s) {
    return !s.empty() && s.size() <= 128 && ranges::all_of(s, [](unsigned char c) {
        return g_ascii_isalnum(c) || c == '_' || c == '-' || c == '.' || c == ':';
    });
}
bool cursor(const string &s) {
    return s.size() == 64 &&
           ranges::all_of(s, [](unsigned char c) { return g_ascii_isdigit(c) || (c >= 'a' && c <= 'f'); });
}

// Outer replies require the exact live revision. A historical record may
// predate it, but must still belong to the requested pane, task or project.
bool belongs(JsonObject *entry, const EvaContext &ctx, const string &scope) {
    auto route = field(entry, "route");
    if (scope == "voice")
        return route == "voice" && absent(entry, "source") && absent(entry, "input") &&
               absent(entry, "reply");
    auto *node = json_object_get_member(entry, "source");
    if ((route != "text" && route != "offline") || !node || !JSON_NODE_HOLDS_OBJECT(node))
        return false;
    auto *source = json_node_get_object(node);
    auto project = field(source, "project_id"), task = field(source, "task_id");
    auto host = field(source, "host_id"), pane = field(source, "pane_id");
    if (!identifier(host) || !identifier(pane) || !number(source, "revision") ||
        (ctx.project_id.empty() ? !absent(source, "project_id") : project != ctx.project_id) ||
        (!absent(source, "task_id") && !identifier(task)))
        return false;
    if (scope == "project")
        return !ctx.project_id.empty();
    if (task != ctx.task_id)
        return false;
    if (scope == "task")
        return !ctx.task_id.empty();
    return scope == "context" && host == ctx.host_id && pane == ctx.pane_id;
}

optional<string> entry_text(JsonObject *entry, const EvaContext &ctx, const string &scope) {
    if (!identifier(field(entry, "turn_id")) || !belongs(entry, ctx, scope))
        return {};
    auto when = number(entry, "created_at_ms").value_or(0);
    if (!when || when > 253402300799999ULL)
        return {};
    for (auto key : {"generated", "displayed", "interrupted", "finished", "recovered_after_restart"}) {
        auto *n = json_object_get_member(entry, key);
        if (!n || json_node_get_value_type(n) != G_TYPE_BOOLEAN)
            return {};
    }
    if (!absent(entry, "generated_samples") || !absent(entry, "confirmed_played_samples")) {
        auto generated = number(entry, "generated_samples"),
             played = number(entry, "confirmed_played_samples");
        if (!generated || !played || *played > *generated)
            return {};
    }
    if (!absent(entry, "end")) {
        static constexpr string_view endings[]{
            "response_complete", "interrupted",        "next_voice_turn",  "audio_stopped", "error",
            "observation_lost",  "resources_released", "restarted_unknown"};
        if (ranges::find(endings, field(entry, "end")) == end(endings))
            return {};
    }
    if (!absent(entry, "receipts")) {
        auto *node = json_object_get_member(entry, "receipts");
        if (!JSON_NODE_HOLDS_OBJECT(node))
            return {};
        auto *receipts = json_node_get_object(node);
        for (auto key : {"tool_calls", "succeeded", "partial", "failed_or_cancelled", "unknown"}) {
            auto count = number(receipts, key);
            if (!count || *count > G_MAXUINT32)
                return {};
        }
    }
    g_autoptr(GDateTime) time = g_date_time_new_from_unix_local(when / 1000);
    if (!time)
        return {};
    auto route = field(entry, "route");
    string result = ui::take(g_date_time_format(time, "%Y-%m-%d  %H:%M")) + "    ·    " +
                    (route == "voice"     ? "Voice"
                     : route == "offline" ? "Offline"
                                          : "Text");
    if (json_object_get_boolean_member(entry, "interrupted"))
        result += "    ·    Interrupted";
    else if (!json_object_get_boolean_member(entry, "finished"))
        result += "    ·    Unfinished";
    auto mode = field(entry, "text");
    if (mode == "shown" && route != "voice") {
        for (auto key : {"input", "reply"}) {
            if (absent(entry, key))
                continue;
            auto *n = json_object_get_member(entry, key);
            auto s = field(entry, key);
            if (json_node_get_value_type(n) != G_TYPE_STRING || s.size() > text_limit)
                return {};
            result += (strcmp(key, "input") ? "\nEva    " : "\nYou    ") + s;
        }
    } else {
        if (!absent(entry, "input") || !absent(entry, "reply"))
            return {};
        if (mode == "earlier_session")
            result += "\nText belonged to an earlier session.";
        else if (mode == "not_recorded")
            result += "\nNo transcript recorded.";
        else if (mode == "withheld_outside_origin")
            result += "\nText is available only in its original pane.";
        else if (mode == "too_large")
            result += "\nText exceeded the page limit.";
        else
            return {};
    }
    return result;
}
} // namespace

namespace eva_dialogue_detail {
Dialogue::Dialogue(EvaContext context, std::function<bool(JsonObject *)> send)
    : context(std::move(context)), send(std::move(send)) {
}

bool Dialogue::start(const string &text) {
    if (waiting())
        return false;
    if (text.size() > text_limit || !g_utf8_validate(text.data(), text.size(), nullptr)) {
        status = "Enter up to 8,192 bytes of UTF-8 text.";
        return false;
    }
    const char *p = text.c_str();
    while (*p && g_unichar_isspace(g_utf8_get_char(p)))
        p = g_utf8_next_char(p);
    if (!*p) {
        status = "Enter a message for Eva.";
        return false;
    }
    auto id = ui::take(g_uuid_string_random());
    auto *body = request("dialogue_start", id);
    json_object_set_object_member(body, "context", context.encode());
    json_object_set_string_member(body, "text", text.c_str());
    json_object_set_null_member(body, "approved_selection");
    if (!send(body)) {
        status = "Eva is unavailable. Your message was not sent.";
        return false;
    }
    turn = id;
    receipt.clear();
    reply.clear();
    status = "Waiting for Eva…";
    return true;
}

void Dialogue::cancel() {
    if (!waiting())
        return;
    auto id = exchange(turn, {});
    status = send(request("dialogue_cancel", id)) ? "Stop requested." : "Unable to confirm cancellation.";
}
void Dialogue::displayed() {
    if (!receipt.empty())
        send(request("dialogue_displayed", exchange(receipt, {})));
}

void Dialogue::clear_history() {
    pending = 0;
    cursors.clear();
    next.clear();
    scope.clear();
    history.clear();
    history_status.clear();
}

void Dialogue::load(const string &selected, bool more) {
    if (loading() || (more && (scope != selected || !older())))
        return;
    if (selected != "context" && selected != "voice" && (selected != "task" || context.task_id.empty()) &&
        (selected != "project" || context.project_id.empty()))
        return;
    // Never reuse a page number on dialog reopen within the GTK process.
    static uint64_t sequence = 0;
    if (!more)
        clear_history();
    scope = selected;
    auto *body = request("dialogue_history");
    json_object_set_int_member(body, "request_id", ++sequence);
    json_object_set_object_member(body, "context", context.encode());
    json_object_set_string_member(body, "scope", scope.c_str());
    if (more)
        json_object_set_string_member(body, "before", next.c_str());
    else
        json_object_set_null_member(body, "before");
    if (!send(body)) {
        history_status = "Could not request history.";
        return;
    }
    pending = sequence;
    history_status = "Loading history…";
}

bool Dialogue::page(JsonObject *o) {
    auto *node = json_object_get_member(o, "entries");
    if (!node || !JSON_NODE_HOLDS_ARRAY(node))
        return false;
    auto *entries = json_node_get_array(node);
    auto n = json_array_get_length(entries);
    if (n > 8)
        return false;
    auto after = field(o, "next_before");
    if (!absent(o, "next_before") && (!cursor(after) || after == next || cursors.contains(after) || !n))
        return false;
    size_t bytes = 0;
    for (unsigned i = 0; i < n; ++i) {
        auto *v = json_array_get_element(entries, i);
        if (!JSON_NODE_HOLDS_OBJECT(v))
            return false;
        g_autofree char *json = json_to_string(v, false);
        bytes += strlen(json);
        if (bytes > 48 * 1024)
            return false;
        auto *entry = json_node_get_object(v);
        auto id = field(entry, "cursor");
        auto text = entry_text(entry, context, scope);
        if (!text || !cursor(id) || !cursors.insert(id).second)
            return false;
        if (cursors.size() <= 32) {
            if (!history.empty())
                history += "\n\n";
            history += *text;
        }
    }
    next = after;
    history_status = cursors.empty()        ? "No history in this scope."
                     : cursors.size() >= 32 ? "Showing the newest 32 turns."
                                            : "Newest first";
    return true;
}

Dialogue::Change Dialogue::observe(JsonObject *o) {
    auto type = field(o, "type");
    if (type == "dialogue_history_withdrawn") {
        clear_history();
        reply.clear();
        turn.clear();
        receipt.clear();
        status = history_status = "Eva cleared the view because the desktop is locked or unavailable.";
        return Change::Withdrawn;
    }
    if (!context.matches(o))
        return Change::None;
    auto state = field(o, "status");
    if (type == "dialogue_history" && loading() && pending == number(o, "request_id") &&
        scope == field(o, "scope")) {
        pending = 0;
        if (state != "ok" || !page(o)) {
            clear_history();
            history_status = state == "desktop_locked_or_unknown" ? "Unlock the desktop to view history."
                             : state == "history_cursor_stale"
                                 ? "History changed. Load again from the newest turn."
                             : state == "ok" ? "History page rejected."
                                             : "History is unavailable for this scope.";
        }
        return Change::Page;
    }
    if (type != "dialogue" || !waiting() || turn != field(o, "turn_id"))
        return Change::None;
    if (state == "generating" || state == "waiting_provider" || state == "using_tool" ||
        state == "using_tool_get_task_status" || state == "using_tool_search_memory" ||
        state == "using_tool_list_goals") {
        status = "Waiting for Eva…";
        return Change::Turn;
    }
    auto text = field(o, "reply");
    if ((state == "generated" || state == "offline") && !text.empty() && text.size() <= text_limit) {
        reply = std::move(text);
        receipt = turn;
        status = state == "offline" ? "Local companion mode" : "Reply ready";
    } else if (state == "cancelled" || state == "provider_Cancelled")
        status = "Reply stopped.";
    else if (state == "stale_context" || state == "generated_for_previous_context")
        status = "This reply belongs to an earlier context.";
    else if (state == "provider_Busy")
        status = "Eva is busy. Try again shortly.";
    else if (state == "provider_Timeout")
        status = "The provider timed out. You can try again.";
    else if (state == "provider_Disabled" || state == "provider_CredentialMissing")
        status = "Eva has no configured text provider.";
    else
        status = "Eva could not complete this reply.";
    turn.clear();
    return Change::Turn;
}
} // namespace eva_dialogue_detail

namespace {
using namespace ui;
constexpr auto dialog_key = "temper-eva-dialogue";
GtkWidget *text_view(GtkWidget *box, bool editable, const char *name) {
    auto *view = GTK_TEXT_VIEW(gtk_text_view_new());
    gtk_text_view_set_wrap_mode(view, GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin(view, 12);
    gtk_text_view_set_right_margin(view, 12);
    gtk_text_view_set_top_margin(view, 10);
    gtk_text_view_set_bottom_margin(view, 10);
    gtk_text_view_set_editable(view, editable);
    gtk_text_view_set_cursor_visible(view, editable);
    gtk_text_buffer_set_enable_undo(gtk_text_view_get_buffer(view), false);
    gtk_accessible_update_property(GTK_ACCESSIBLE(view), GTK_ACCESSIBLE_PROPERTY_LABEL, name, -1);
    auto *scroller = add(box, scroll(GTK_WIDGET(view)));
    gtk_scrolled_window_set_has_frame(GTK_SCROLLED_WINDOW(scroller), true);
    if (editable) {
        gtk_widget_set_vexpand(scroller, false);
        gtk_widget_set_size_request(scroller, -1, 100);
    }
    return GTK_WIDGET(view);
}

GtkTextBuffer *buffer(GtkWidget *view) {
    return gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
}
void replace(GtkWidget *view, const string &text) {
    gtk_text_buffer_set_text(buffer(view), text.c_str(), -1);
}
struct View {
    Dialogue model;
    GtkWidget *draft{}, *reply{}, *status{}, *send{}, *cancel{}, *history{}, *scope{}, *hint{}, *load{},
        *older{};
    vector<string> scopes{"context"};
    explicit View(shared_ptr<EvaChannel> channel)
        : model(channel->context(), [channel](JsonObject *o) { return channel->send(o); }) {}
    void update_turn() {
        gtk_label_set_text(GTK_LABEL(status), model.status.c_str());
        gtk_widget_set_sensitive(send, !model.waiting());
        gtk_text_view_set_editable(GTK_TEXT_VIEW(draft), !model.waiting());
        gtk_widget_set_sensitive(cancel, model.waiting());
    }
    void update_page() {
        gtk_label_set_text(GTK_LABEL(hint), model.history_status.c_str());
        gtk_widget_set_sensitive(load, !model.loading());
        gtk_widget_set_sensitive(older, model.older());
    }
    void fetch(bool more) {
        auto selected = gtk_drop_down_get_selected(GTK_DROP_DOWN(scope));
        if (selected >= scopes.size())
            return;
        model.load(scopes[selected], more);
        if (!more)
            replace(history, model.history);
        update_page();
    }
    void submit() {
        GtkTextIter first, last;
        auto *b = buffer(draft);
        gtk_text_buffer_get_bounds(b, &first, &last);
        // Read at most one extra character before the stricter byte check.
        if (gtk_text_buffer_get_char_count(b) > int(text_limit))
            gtk_text_buffer_get_iter_at_offset(b, &last, int(text_limit + 1));
        if (model.start(take(gtk_text_buffer_get_text(b, &first, &last, true))))
            replace(reply, {});
        update_turn();
    }
    void receive(JsonObject *o) {
        auto change = model.observe(o);
        if (change == Dialogue::Change::None)
            return;
        if (change == Dialogue::Change::Page || change == Dialogue::Change::Withdrawn) {
            replace(history, model.history);
            update_page();
        }
        if (change == Dialogue::Change::Turn || change == Dialogue::Change::Withdrawn) {
            replace(reply, model.reply);
            update_turn();
            if (change == Dialogue::Change::Withdrawn || !model.reply.empty())
                replace(draft, {});
            // Like the native hosts, acknowledge only a mapped reply. A turn
            // arriving while History is open waits until the user switches back.
            if (!model.reply.empty() && gtk_widget_get_mapped(reply))
                model.displayed();
        }
    }
};
} // namespace

void eva_dialogue(GtkWindow *parent, shared_ptr<EvaChannel> channel, string draft) {
    if (!parent || !channel || !channel->active())
        return;
    auto *windows = gtk_window_get_toplevels();
    for (guint i = 0; i < g_list_model_get_n_items(windows); ++i) {
        g_autoptr(GtkWindow) existing = GTK_WINDOW(g_list_model_get_item(windows, i));
        if (gtk_window_get_transient_for(existing) == parent &&
            g_object_get_data(G_OBJECT(existing), dialog_key)) {
            gtk_window_present(existing);
            return;
        }
    }
    auto v = make_shared<View>(channel);
    auto *book = gtk_notebook_new();
    auto *d = dialog(parent, "Ask Eva", 620, 540, book);
    g_object_set_data(G_OBJECT(d), dialog_key, GINT_TO_POINTER(1));
    auto *chat = pad(column(10), 16);
    gtk_notebook_append_page(GTK_NOTEBOOK(book), chat, gtk_label_new("Ask Eva"));
    auto *head = add(chat, row());
    add(head, label("Eva", "title"));
    v->status = add(head, expand(label("", "muted")));
    v->reply = text_view(chat, false, "Eva reply");
    connect(v->reply, "map", [v] { v->model.displayed(); });
    add(chat, label("Message"));
    v->draft = text_view(chat, true, "Your message");
    if (g_utf8_validate(draft.data(), draft.size(), nullptr))
        replace(v->draft, draft);
    auto *notice =
        add(chat, label("Send shares your message and pane reference with Eva. Its configured provider may "
                        "process the message. No terminal output or files are attached.",
                        "muted"));
    gtk_label_set_ellipsize(GTK_LABEL(notice), PANGO_ELLIPSIZE_NONE);
    gtk_label_set_wrap(GTK_LABEL(notice), true);
    auto *actions = add(chat, row());
    add(actions, expand(label("Ctrl+Enter to send  ·  Up to 8,192 bytes", "caption")));
    v->cancel = add(actions, button("Cancel", [v] {
                        v->model.cancel();
                        v->update_turn();
                    }));
    v->send = add(actions, styled(button("Send", [v] { v->submit(); }), "suggested-action"));
    auto *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect_object(keys, "key-pressed",
                            G_CALLBACK(+[](GtkEventControllerKey *, guint key, guint, GdkModifierType state,
                                           GtkWidget *send) -> gboolean {
                                if ((key != GDK_KEY_Return && key != GDK_KEY_KP_Enter) ||
                                    (state & gtk_accelerator_get_default_mod_mask()) != GDK_CONTROL_MASK)
                                    return false;
                                if (gtk_widget_is_sensitive(send))
                                    g_signal_emit_by_name(send, "clicked");
                                return true;
                            }),
                            v->send, G_CONNECT_DEFAULT);
    gtk_widget_add_controller(v->draft, keys);
    v->update_turn();

    auto *page = pad(column(10), 16);
    gtk_notebook_append_page(GTK_NOTEBOOK(book), page, gtk_label_new("History"));
    add(page, label("Read-only history", "title"));
    auto *tools = add(page, row());
    vector<const char *> names{"This pane"};
    if (!channel->context().task_id.empty()) {
        names.push_back("Current task");
        v->scopes.emplace_back("task");
    }
    if (!channel->context().project_id.empty()) {
        names.push_back("Current project");
        v->scopes.emplace_back("project");
    }
    names.push_back("Voice activity");
    v->scopes.emplace_back("voice");
    names.push_back(nullptr);
    v->scope = add(tools, expand(gtk_drop_down_new_from_strings(names.data())));
    v->load = add(tools, button("Load history", [v] { v->fetch(false); }));
    v->older = add(tools, button("Older", [v] { v->fetch(true); }));
    v->history = text_view(page, false, "Eva history");
    v->hint = add(page, label("", "muted"));
    v->model.history_status = "Choose a scope and load history. Voice activity has no transcripts.";
    v->update_page();
    g_signal_connect(v->scope, "notify::selected", G_CALLBACK(+[](GtkDropDown *, GParamSpec *, View *view) {
                         view->model.clear_history();
                         replace(view->history, {});
                         view->update_page();
                     }),
                     v.get());
    connect(GTK_WIDGET(d), "unrealize", [v] { v->model.cancel(); });
    channel->listen(d, [v](JsonObject *message) { v->receive(message); });
    gtk_window_present(d);
    gtk_widget_grab_focus(v->draft);
}
} // namespace temper
