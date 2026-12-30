#include "eva_dialogue.hpp"
#include "eva_conversation.hpp"
#include "eva_materials_ui.hpp"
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
std::optional<std::string> history_entry_text(JsonObject *entry, const EvaContext &ctx,
                                              const std::string &scope) {
    return entry_text(entry, ctx, scope);
}
Dialogue::Dialogue(EvaContext context, std::function<bool(JsonObject *)> send)
    : context(std::move(context)), send(std::move(send)) {
}

bool Dialogue::start(const string &text, materials::Upload *upload) {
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
    if (!upload)
        json_object_set_null_member(body, "approved_selection");
    else if (!upload->authorize(body, context)) {
        json_object_unref(body);
        status = "Review the project materials again before sending.";
        return false;
    }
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
void Dialogue::clear_card() {
    clear_history();
    turn.clear();
    receipt.clear();
    status.clear();
    reply.clear();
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
    else if (state.starts_with("workspace_context_"))
        status = "Eva did not accept the review. Check the support and review the materials again.";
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
using eva_dialogue_detail::Conversation;
using Choice = eva_dialogue_detail::Operation;

GtkWidget *description(GtkWidget *box, const string &value = {}, const char *style = nullptr) {
    auto *l = add(box, label(value, style));
    gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_NONE);
    gtk_label_set_wrap(GTK_LABEL(l), true);
    gtk_label_set_wrap_mode(GTK_LABEL(l), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_max_width_chars(GTK_LABEL(l), 66);
    return l;
}

struct View : enable_shared_from_this<View> {
    Dialogue model;
    shared_ptr<materials::Editor> materials_editor;
    GtkNotebook *pages{};
    Conversation session;
    Choice choice = Choice::None;
    GtkWidget *mode{}, *state{}, *pause{}, *resume{}, *reset{}, *sources{}, *review{}, *count{}, *question{},
        *confirm{}, *dismiss{}, *approval{}, *offer{}, *claim{}, *entry{}, *ticket{}, *revoke{}, *transfer{},
        *controls{};
    bool revealed = false, closed = false;
    GtkWidget *draft{}, *reply{}, *status{}, *send{}, *cancel{}, *history{}, *scope{}, *hint{}, *load{},
        *older{};
    vector<string> scopes{"context"};
    explicit View(shared_ptr<EvaChannel> channel)
        : model(channel->context(), [channel](JsonObject *o) { return channel->send(o); }), session(channel) {
    }
    bool available() const { return session.ready() && !model.waiting() && choice == Choice::None; }
    void update_session() {
        gtk_label_set_text(GTK_LABEL(mode),
                           !session.ready() ? "Sending is paused. See the Conversation tab."
                           : session.paused()
                               ? "Single question · Previous exchanges stay out of this request."
                               : "Continuous dialogue · Eva may send earlier exchanges to its provider.");
        gtk_label_set_text(GTK_LABEL(state), session.status().c_str());
        gtk_widget_set_sensitive(send, available());
        if (materials_editor)
            materials_editor->enable(available(), session.paused());
        gtk_widget_set_sensitive(controls, available());
        visible(pause, !session.paused());
        visible(resume, session.paused());
        gtk_widget_set_sensitive(transfer, available());
        bool have_code = !session.code().empty();
        visible(ticket, have_code);
        visible(revoke, have_code);
        gtk_widget_set_sensitive(revoke, !session.busy());
        if (session.code() != gtk_label_get_text(GTK_LABEL(ticket)))
            gtk_label_set_text(GTK_LABEL(ticket), session.code().c_str());
        if (!session.count())
            revealed = false;
        gtk_widget_set_sensitive(review, session.count() > 0);
        gtk_button_set_label(GTK_BUTTON(review), revealed ? "Hide sources" : "Review sources");
        string note = session.count() == 0 ? "No earlier exchanges reported for this request."
                      : session.count() == 1
                          ? "One earlier exchange used for the latest request."
                          : to_string(session.count()) + " earlier exchanges used for the latest request.";
        gtk_label_set_text(GTK_LABEL(count), note.c_str());
        if (!revealed)
            replace(sources, {});
        visible(approval, choice != Choice::None);
    }
    void ask(Choice action) {
        if (!available())
            return;
        string msg, caption;
        if (action == Choice::Resume && session.paused()) {
            msg = "Allow Eva to send up to six recent exchanges from this conversation to its provider with "
                  "your next questions? Pause or close this dialog to return to single questions.";
            caption = "Allow continuous dialogue";
        } else if (action == Choice::Clear) {
            msg = "Reset working context for this pane? Eva will forget its conversation and memory grants. "
                  "Read-only history remains available.";
            caption = "Confirm reset";
        } else if (action == Choice::Export) {
            msg = "Anyone with this one-use code in the same project and task can move the conversation to "
                  "their window within five minutes. Closing this dialog requests revocation.";
            caption = "Create code";
        } else if (action == Choice::Import) {
            if (!Conversation::valid_code(gtk_editable_get_text(GTK_EDITABLE(entry)))) {
                gtk_label_set_text(GTK_LABEL(state),
                                   "Enter the 32 lowercase hexadecimal characters from the other window.");
                return;
            }
            msg = "Move the conversation from the other window to this pane? It leaves the original window. "
                  "Eva will keep previous exchanges out of new requests until you resume.";
            caption = "Confirm move";
        } else
            return;
        gtk_label_set_text(GTK_LABEL(question), msg.c_str());
        gtk_button_set_label(GTK_BUTTON(confirm), caption.c_str());
        choice = action;
        update_session();
        gtk_widget_grab_focus(dismiss);
    }
    void decide(bool yes) {
        auto action = exchange(choice, Choice::None);
        if (yes && available()) {
            if (action == Choice::Resume)
                session.resume();
            else if (action == Choice::Clear)
                session.reset();
            else if (action == Choice::Export)
                session.offer();
            else if (action == Choice::Import)
                session.claim(gtk_editable_get_text(GTK_EDITABLE(entry)));
        }
        if (action == Choice::Import)
            gtk_editable_set_text(GTK_EDITABLE(entry), "");
        update_session();
    }
    void expiry() {
        if (closed || session.code().empty())
            return;
        if (session.tick())
            update_session();
        else
            later(
                [weak = weak_from_this()] {
                    if (auto self = weak.lock())
                        self->expiry();
                },
                1000);
    }
    void update_turn() {
        gtk_label_set_text(GTK_LABEL(status), model.status.c_str());
        update_session();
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
        if (scopes[selected] == "context" && session.history_available()) {
            model.clear_history();
            model.history_status = "Open Moved history to read this pane and its transferred exchanges.";
        } else
            model.load(scopes[selected], more);
        if (!more)
            replace(history, model.history);
        update_page();
    }
    void submit() {
        if (!available())
            return;
        GtkTextIter first, last;
        auto *b = buffer(draft);
        gtk_text_buffer_get_bounds(b, &first, &last);
        // Read at most one extra character before the stricter byte check.
        if (gtk_text_buffer_get_char_count(b) > int(text_limit))
            gtk_text_buffer_get_iter_at_offset(b, &last, int(text_limit + 1));
        if (model.start(take(gtk_text_buffer_get_text(b, &first, &last, true)))) {
            replace(reply, {});
            session.forget_sources();
        }
        update_turn();
    }
    bool ask_materials(const string &text, materials::Upload &upload) {
        if (closed || !available() || !model.start(text, &upload))
            return false;
        replace(reply, {});
        session.forget_sources();
        gtk_notebook_set_current_page(pages, 0);
        update_turn();
        return true;
    }
    void receive(JsonObject *o) {
        if (materials_editor)
            materials_editor->receive(o);
        auto generation = session.generation();
        bool had_code = !session.code().empty();
        if (session.observe(o, model.current_turn())) {
            if (generation != session.generation()) {
                choice = Choice::None;
                gtk_editable_set_text(GTK_EDITABLE(entry), "");
                model.clear_card();
                replace(draft, {});
                if (materials_editor)
                    materials_editor->reset();
                replace(reply, {});
                replace(history, {});
                update_page();
            }
            if (!had_code && !session.code().empty())
                expiry();
            update_turn();
        }
        auto change = model.observe(o);
        if (change == Dialogue::Change::Withdrawn && materials_editor)
            materials_editor->reset();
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

bool open_dialogue(GtkWindow *parent, shared_ptr<EvaChannel> channel, const string &draft,
                   const materials::Packet *imported) {
    if (!parent || !channel || !channel->active())
        return false;
    auto *windows = gtk_window_get_toplevels();
    for (guint i = 0; i < g_list_model_get_n_items(windows); ++i) {
        g_autoptr(GtkWindow) existing = GTK_WINDOW(g_list_model_get_item(windows, i));
        if (gtk_window_get_transient_for(existing) == parent &&
            g_object_get_data(G_OBJECT(existing), dialog_key)) {
            if (!imported)
                gtk_window_present(existing);
            return false;
        }
    }
    if (imported) {
        if (!channel->extended() || imported->project.empty() ||
            imported->project != channel->context().project_id)
            return false;
        try {
            imported->encode();
        } catch (const std::exception &) {
            return false;
        }
    }
    auto v = make_shared<View>(channel);
    auto *book = gtk_notebook_new();
    auto *d = dialog(parent, "Ask Eva", 640, 620, book);
    v->pages = GTK_NOTEBOOK(book);
    g_object_set_data(G_OBJECT(d), dialog_key, GINT_TO_POINTER(1));
    auto *chat = pad(column(10), 16);
    gtk_notebook_append_page(GTK_NOTEBOOK(book), chat, gtk_label_new("Ask Eva"));
    auto *head = add(chat, row());
    add(head, label("Eva", "title"));
    v->status = add(head, expand(label("", "muted")));
    v->mode = description(chat);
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
    auto *panel = pad(column(10), 16);
    gtk_notebook_append_page(GTK_NOTEBOOK(book), panel, gtk_label_new("Conversation"));
    add(panel, label("Working context", "title"));
    v->state = description(panel);
    v->controls = add(panel, row());
    v->resume = add(v->controls, button("Resume", [v] { v->ask(Choice::Resume); }));
    v->pause = add(v->controls, button("Pause", [v] {
                       v->session.pause();
                       v->update_session();
                   }));
    v->reset = add(v->controls, button("Reset conversation", [v] { v->ask(Choice::Clear); }));
    auto *move = add(panel, column(6));
    auto &context = channel->context();
    visible(move, !context.project_id.empty());
    auto location = "Move within project " + context.project_id;
    if (!context.task_id.empty())
        location += " · Task " + context.task_id;
    description(move, location, "title");
    v->transfer = add(move, row());
    v->offer = add(v->transfer, button("Offer move", [v] { v->ask(Choice::Export); }));
    v->entry = add(v->transfer, expand(gtk_password_entry_new()));
    g_object_set(v->entry, "placeholder-text", "One-use code", nullptr);
    gtk_editable_set_enable_undo(GTK_EDITABLE(v->entry), false);
    v->claim = add(v->transfer, button("Move here", [v] { v->ask(Choice::Import); }));
    auto *issued = add(move, row());
    v->ticket = add(issued, expand(label("", "monospace")));
    gtk_label_set_selectable(GTK_LABEL(v->ticket), true);
    v->revoke = add(issued, button("Revoke code", [v] {
                        v->session.revoke();
                        v->update_session();
                    }));
    v->approval = add(panel, column(6));
    v->question = description(v->approval);
    auto *options = add(v->approval, row());
    v->dismiss = add(options, button("Go back", [v] { v->decide(false); }));
    v->confirm = add(options, button("Confirm", [v] { v->decide(true); }));
    add(panel, gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    auto *tools2 = add(panel, row());
    v->count = expand(description(tools2));
    v->review = add(tools2, button("Review sources", [v] {
                        v->revealed = !v->revealed && v->session.count() > 0;
                        if (v->revealed)
                            replace(v->sources, v->session.sources());
                        v->update_session();
                    }));
    v->sources = text_view(panel, false, "Earlier exchanges sent with the latest request");
    gtk_notebook_append_page(GTK_NOTEBOOK(book), v->session.history_widget(), gtk_label_new("Moved history"));
    if (channel->extended() && !context.project_id.empty()) {
        v->materials_editor = materials::materials_page(
            buffer(v->draft), channel,
            [weak = weak_ptr(v)](const string &question, materials::Upload &upload) {
                auto view = weak.lock();
                return view && view->ask_materials(question, upload);
            },
            imported);
        int page =
            gtk_notebook_append_page(v->pages, v->materials_editor->widget(), gtk_label_new("Materials"));
        if (imported)
            gtk_notebook_set_current_page(v->pages, page);
    }
    connect(GTK_WIDGET(d), "unrealize", [v] {
        v->closed = true;
        v->model.cancel();
        v->session.close();
    });
    channel->listen(d, [v](JsonObject *message) { v->receive(message); });
    v->session.open();
    v->update_turn();
    gtk_window_present(d);
    if (!imported)
        gtk_widget_grab_focus(v->draft);
    return true;
}
} // namespace

void eva_dialogue(GtkWindow *parent, shared_ptr<EvaChannel> channel, string draft) {
    open_dialogue(parent, std::move(channel), draft, nullptr);
}

bool eva_dialogue_materials(GtkWindow *parent, shared_ptr<EvaChannel> channel,
                            const materials::Packet &draft) {
    return open_dialogue(parent, std::move(channel), {}, &draft);
}
} // namespace temper
