#include "eva_conversation.hpp"
#include "eva_dialogue.hpp"
#include "ui.hpp"
#include <algorithm>
#include <cstring>
#include <map>
#include <set>
#include <utility>

namespace temper {
namespace {
using namespace std;
using Op = eva_dialogue_detail::Operation;
string field(JsonObject *o, const char *key) {
    auto *n = json_object_get_member(o, key);
    return n && json_node_get_value_type(n) == G_TYPE_STRING ? json_node_get_string(n) : "";
}
bool null_field(JsonObject *o, const char *key) {
    auto *n = json_object_get_member(o, key);
    return n && JSON_NODE_HOLDS_NULL(n);
}
JsonArray *array_field(JsonObject *o, const char *key) {
    auto *n = json_object_get_member(o, key);
    return n && JSON_NODE_HOLDS_ARRAY(n) ? json_node_get_array(n) : nullptr;
}
bool empty_array(JsonObject *o, const char *key) {
    auto *a = array_field(o, key);
    return !json_object_has_member(o, key) || (a && !json_array_get_length(a));
}
bool valid_id(const string &s) {
    return !s.empty() && s.size() <= 128 && ranges::all_of(s, [](unsigned char c) {
        return g_ascii_isalnum(c) || c == '_' || c == '-' || c == '.' || c == ':';
    });
}
bool valid_cursor(const string &s) {
    return s.size() == 64 &&
           ranges::all_of(s, [](unsigned char c) { return g_ascii_isdigit(c) || (c >= 'a' && c <= 'f'); });
}
bool flag_is(JsonObject *o, const char *key, bool expected) {
    auto *v = json_object_get_member(o, key);
    return v && json_node_get_value_type(v) == G_TYPE_BOOLEAN && bool(json_node_get_boolean(v)) == expected;
}

// A consumed move belongs to this exact connection and immutable context.
// Reopening the window still requires a fresh control reply with the same
// conversation ID. No code, transcript, cursor or request survives closing.
auto &imports() {
    static map<weak_ptr<EvaChannel>, string, owner_less<>> grants;
    erase_if(grants, [](const auto &item) {
        auto c = item.first.lock();
        return !c || !c->active();
    });
    return grants;
}

optional<string> moved_entry(JsonObject *entry, const EvaContext &context) {
    auto *node = json_object_get_member(entry, "source");
    if (!node || !JSON_NODE_HOLDS_OBJECT(node))
        return {};
    auto *source = json_node_get_object(node);
    auto host = field(source, "host_id"), pane = field(source, "pane_id");
    if (!valid_id(host) || !valid_id(pane) || json_object_get_size(source) != 5 ||
        context.project_id.empty() || field(source, "project_id") != context.project_id ||
        (context.task_id.empty() ? !null_field(source, "task_id")
                                 : field(source, "task_id") != context.task_id))
        return {};
    bool local = host == context.host_id && pane == context.pane_id;
    // TransferredDialogueHistoryV1 extends only Context. Foreign origins
    // must be complete live text pairs, never offline, voice or redacted rows.
    if (!local &&
        (field(entry, "route") != "text" || field(entry, "text") != "shown" ||
         field(entry, "input").empty() || field(entry, "reply").empty() ||
         !flag_is(entry, "generated", true) || !flag_is(entry, "finished", true) ||
         !flag_is(entry, "interrupted", false) || !flag_is(entry, "recovered_after_restart", false)))
        return {};
    auto origin = context;
    origin.host_id = host;
    origin.pane_id = pane;
    auto text = eva_dialogue_detail::history_entry_text(entry, origin, "context");
    if (!text)
        return {};
    return (local ? "This pane" : "Moved from " + host + " · pane " + pane) + "\n" + *text;
}
bool control(Op op) {
    return op == Op::Pause || op == Op::Resume || op == Op::Clear || op == Op::ImportStatus;
}
bool matches(Op op, JsonObject *message) {
    auto type = field(message, "type");
    if (op == Op::None)
        return false;
    if (type == "operation_error") {
        auto topic = field(message, "operation");
        return topic == "privacy" ||
               topic == (control(op) ? "conversation_context" : "conversation_transfer");
    }
    if (control(op))
        return type == "conversation_context" && null_field(message, "turn_id");
    if (type != "conversation_transfer")
        return false;
    auto status = field(message, "status");
    if (status == "transfer_unavailable")
        return true;
    if (op == Op::Revoke)
        return status == "revoked";
    if (status == "transfer_busy")
        return true;
    if (op == Op::Import)
        return status == "imported" || status == "transfer_already_here" ||
               status == "transfer_destination_has_history";
    return status == "exported" || status == "transfer_limit" || status == "transfer_no_conversation";
}
// Keep only the type of one outstanding receipt across a quick close/reopen.
// This table holds neither channel ownership nor conversation data.
auto &draining() {
    static map<weak_ptr<EvaChannel>, Op, owner_less<>> requests;
    erase_if(requests, [](const auto &item) {
        auto c = item.first.lock();
        return !c || !c->active();
    });
    return requests;
}
void drain(Op &op, JsonObject *message) {
    if (!matches(op, message))
        return;
    if (op == Op::Import && field(message, "status") == "imported")
        op = Op::ImportStatus;
    else if (op == Op::ExportThenRevoke)
        op = Op::Revoke;
    else
        op = Op::None;
}
} // namespace

void eva_conversation_observe(const shared_ptr<EvaChannel> &channel, JsonObject *message) {
    if (message && field(message, "type") == "conversation_transfer" && field(message, "status") == "moved" &&
        channel && channel->context().matches(message))
        imports().erase(channel);
    auto &requests = draining();
    auto it = requests.find(channel);
    if (it == requests.end() || !message ||
        (field(message, "type") != "operation_error" && !channel->context().matches(message)))
        return;
    drain(it->second, message);
    if (it->second == Op::None)
        requests.erase(it);
}

namespace eva_dialogue_detail {
struct Conversation::History {
    Conversation &session;
    string text, status, next;
    set<string> cursors, boundaries;
    uint64_t pending = 0;
    bool confirmed = false;
    GWeakRef page{};
    GtkWidget *load{}, *older{}, *hide{}, *hint{}, *view{};

    explicit History(Conversation &session) : session(session) { g_weak_ref_init(&page, nullptr); }
    ~History() { g_weak_ref_clear(&page); }

    void paint(bool replace = false) {
        g_autoptr(GtkWidget) root = static_cast<GtkWidget *>(g_weak_ref_get(&page));
        if (!root)
            return;
        if (replace) {
            auto *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
            gtk_text_buffer_set_text(buffer, session.history_text().c_str(), -1);
        }
        gtk_label_set_text(GTK_LABEL(hint), status.c_str());
        gtk_widget_set_sensitive(load, !pending && session.ready());
        gtk_widget_set_sensitive(older, session.ready() && session.history_older());
        gtk_widget_set_sensitive(hide, pending || !text.empty());
        ui::visible(root, session.history_available());
    }
    void clear(string reason = {}) {
        text.clear();
        next.clear();
        cursors.clear();
        boundaries.clear();
        pending = 0;
        status = std::move(reason);
        paint(true);
    }
    bool parse(JsonObject *o) {
        auto *items = array_field(o, "entries");
        if (!items || json_array_get_length(items) > 8)
            return false;
        auto cursor = field(o, "next_before");
        if (!null_field(o, "next_before") &&
            (!valid_cursor(cursor) || !json_array_get_length(items) || !boundaries.insert(cursor).second))
            return false;
        size_t bytes = 0;
        for (guint i = 0; i < json_array_get_length(items); ++i) {
            auto *node = json_array_get_element(items, i);
            if (!JSON_NODE_HOLDS_OBJECT(node))
                return false;
            g_autofree char *encoded = json_to_string(node, false);
            bytes += strlen(encoded);
            if (bytes > 48 * 1024)
                return false;
            auto *entry = json_node_get_object(node);
            auto key = field(entry, "cursor");
            if (!valid_cursor(key) || !cursors.insert(key).second)
                return false;
            auto turn = moved_entry(entry, session.channel->context());
            if (!turn)
                return false;
            if (cursors.size() <= 32) {
                if (!text.empty())
                    text += "\n\n";
                text += *turn;
            }
        }
        next = cursor;
        status = cursors.empty()        ? "No working history is available."
                 : cursors.size() >= 32 ? "Showing the newest 32 turns."
                                        : "Newest first";
        return true;
    }
    bool observe(JsonObject *o) {
        auto *value = json_object_get_member(o, "request_id");
        if (!session.history_loading() || !value || json_node_get_value_type(value) != G_TYPE_INT64 ||
            json_node_get_int(value) != static_cast<gint64>(pending) || field(o, "scope") != "context")
            return false;
        pending = 0;
        auto result = field(o, "status");
        if (result != "ok" || !parse(o))
            clear(result == "history_cursor_stale"        ? "History changed. Load the newest page again."
                  : result == "desktop_locked_or_unknown" ? "Unlock the desktop to view history."
                  : result == "ok"                        ? "History page rejected."
                                                          : "Working history unavailable.");
        else
            paint(true);
        return true;
    }
};

GtkWidget *Conversation::history_widget() {
    using namespace ui;
    auto *page = pad(column(10), 16);
    g_weak_ref_set(&history->page, page);
    add(page, label("Moved history", "title"));
    auto *about = add(page, label("Read-only history for this pane and its moved conversation. "
                                  "Loading it sends no text to the provider."));
    gtk_label_set_ellipsize(GTK_LABEL(about), PANGO_ELLIPSIZE_NONE);
    gtk_label_set_wrap(GTK_LABEL(about), true);
    auto *tools = add(page, row());
    auto weak = weak_ptr(history);
    history->load = add(tools, button("Load moved history", [weak] {
                            if (auto h = weak.lock())
                                h->session.load_history();
                        }));
    history->older = add(tools, button("Older turns", [weak] {
                             if (auto h = weak.lock())
                                 h->session.load_history(true);
                         }));
    history->hide = add(tools, button("Hide history", [weak] {
                            if (auto h = weak.lock())
                                h->clear();
                        }));
    history->view = gtk_text_view_new();
    auto *view = GTK_TEXT_VIEW(history->view);
    gtk_text_view_set_editable(view, false);
    gtk_text_view_set_cursor_visible(view, false);
    gtk_text_view_set_wrap_mode(view, GTK_WRAP_WORD_CHAR);
    gtk_text_buffer_set_enable_undo(gtk_text_view_get_buffer(view), false);
    add(page, scroll(history->view));
    history->hint = add(page, label("", "muted"));
    history->paint(true);
    return page;
}

bool Conversation::history_available() const {
    return opened && !withdrawn && channel->active() && channel->extended() && history->confirmed;
}
bool Conversation::history_loading() const {
    return history_available() && history->pending;
}
bool Conversation::history_older() const {
    return history_available() && !history->pending && !history->next.empty() && history->cursors.size() < 32;
}
const string &Conversation::history_text() const {
    static const string blank;
    return history_available() ? history->text : blank;
}
const string &Conversation::history_status() const {
    return history->status;
}
bool Conversation::load_history(bool older) {
    if (!ready() || !history_available() || history->pending || (older && !history_older()))
        return false;
    // Ordinary Dialogue uses increasing IDs from 1. Retire these separately
    // across every close/reopen, even when the context has not changed.
    static int64_t sequence = int64_t{1} << 62;
    if (sequence == G_MAXINT64)
        return false;
    if (!older)
        history->clear();
    auto *o = json_object_new();
    json_object_set_string_member(o, "type", "dialogue_history");
    json_object_set_string_member(o, "scope", "context");
    json_object_set_object_member(o, "context", channel->context().encode());
    json_object_set_int_member(o, "request_id", ++sequence);
    if (older)
        json_object_set_string_member(o, "before", history->next.c_str());
    else
        json_object_set_null_member(o, "before");
    history->pending = sequence;
    history->status = "Loading working history…";
    history->paint();
    if (channel->send(o))
        return true;
    history->clear("Could not request working history.");
    return false;
}

Conversation::Conversation(shared_ptr<EvaChannel> c)
    : channel(std::move(c)), history(make_shared<History>(*this)) {
}
bool Conversation::valid_code(const string &value) {
    return value.size() == 32 && ranges::all_of(value, [](unsigned char c) {
               return g_ascii_isdigit(c) || (c >= 'a' && c <= 'f');
           });
}
bool Conversation::busy() const {
    return pending != Op::None || retired != Op::None;
}
bool Conversation::ready() const {
    return opened && !withdrawn && channel->active() && !busy() && !id.empty() && code_.empty();
}
void Conversation::forget_sources() {
    sources_.clear();
    source_turn.clear();
    count_ = 0;
}
void Conversation::forget() {
    ++generation_;
    forget_sources();
    id.clear();
    code_.clear();
    paused_ = true;
    history->confirmed = false;
    history->clear();
}
void Conversation::open() {
    if (opened || !channel->active())
        return;
    opened = true;
    withdrawn = false;
    auto &requests = draining();
    if (auto old = requests.extract(channel); !old.empty()) {
        retired = old.mapped();
        status_ = "Waiting for the previous request to finish…";
        return;
    }
    pause();
}
void Conversation::close() {
    if (!opened)
        return;
    auto &requests = draining();
    if (channel->active()) {
        if (!code_.empty())
            revoke();
        else if (pending == Op::Export) {
            // The export may already have been issued by the coordinator.
            pending = Op::None;
            pending = send(Op::Revoke) ? Op::ExportThenRevoke : Op::Export;
        }
        if (busy())
            requests[channel] = retired != Op::None ? retired : pending;
    }
    pending = retired = Op::None;
    forget();
    opened = false;
}
bool Conversation::send(Op op, const string &code) {
    if (!opened || withdrawn || busy() || !channel->active())
        return false;
    auto *o = json_object_new();
    const char *type = op == Op::Export   ? "conversation_transfer_export"
                       : op == Op::Import ? "conversation_transfer_import"
                       : op == Op::Revoke ? "conversation_transfer_revoke"
                                          : "conversation_control";
    json_object_set_string_member(o, "type", type);
    json_object_set_object_member(o, "context", channel->context().encode());
    if (op == Op::Import)
        json_object_set_string_member(o, "code", code.c_str());
    else if (control(op))
        json_object_set_string_member(o, "action",
                                      op == Op::Pause    ? "pause"
                                      : op == Op::Resume ? "resume"
                                                         : "clear");
    pending = op;
    status_ = "Waiting for Eva…";
    if (op == Op::Clear) {
        imports().erase(channel);
        history->confirmed = false;
        history->clear();
    } else if (op == Op::Import || op == Op::Export)
        history->clear();
    else
        history->paint();
    if (channel->send(o))
        return true;
    pending = Op::None;
    if (control(op))
        forget();
    else
        history->paint();
    status_ = "Eva is unavailable. Reopen the dialog to retry.";
    return false;
}
void Conversation::pause() {
    if (!opened || busy() || (!id.empty() && paused_) || !code_.empty())
        return;
    forget_sources();
    send(Op::Pause);
}
void Conversation::resume() {
    if (ready() && paused_)
        send(Op::Resume);
}
void Conversation::reset() {
    if (ready())
        send(Op::Clear);
}
void Conversation::offer() {
    if (!ready() || channel->context().project_id.empty())
        return;
    expires = g_get_monotonic_time() + int64_t(300) * G_USEC_PER_SEC;
    send(Op::Export);
}
void Conversation::claim(const string &code) {
    if (ready() && !channel->context().project_id.empty() && valid_code(code))
        send(Op::Import, code);
}
void Conversation::revoke() {
    if (!busy() && !code_.empty())
        send(Op::Revoke);
}
bool Conversation::tick() {
    if (code_.empty() || g_get_monotonic_time() < expires)
        return false;
    code_.clear();
    status_ = "The one-use code expired.";
    history->paint();
    return true;
}
void Conversation::read_sources(JsonObject *message, const string &turn) {
    auto *ids = array_field(message, "used_turn_ids"), *items = array_field(message, "used_turns");
    if (!ids || !empty_array(message, "used_compacted_turn_ids"))
        return;
    auto n = json_array_get_length(ids);
    if (n > 6 || (!items && (n || json_object_has_member(message, "used_turns"))) ||
        (items && json_array_get_length(items) != n))
        return;
    size_t bytes = 0;
    string text;
    set<string> seen;
    for (guint i = 0; i < n; ++i) {
        auto *key = json_array_get_element(ids, i), *entry = json_array_get_element(items, i);
        if (json_node_get_value_type(key) != G_TYPE_STRING || !JSON_NODE_HOLDS_OBJECT(entry))
            return;
        auto *o = json_node_get_object(entry);
        auto id = field(o, "turn_id"), question = field(o, "user"), answer = field(o, "assistant");
        bytes += question.size() + answer.size();
        if (!valid_id(id) || id == turn || !seen.insert(id).second || id != json_node_get_string(key) ||
            question.empty() || answer.empty() || bytes > 8192)
            return;
        if (i)
            text += "\n\n";
        text += to_string(i + 1) + "    You    " + question + "\n      Eva    " + answer;
    }
    count_ = n;
    sources_ = std::move(text);
    source_turn = turn;
}
void Conversation::receive_control(JsonObject *message) {
    auto next_id = field(message, "conversation_id");
    auto *flag = json_object_get_member(message, "paused");
    auto *ids = array_field(message, "used_turn_ids");
    if (!valid_code(next_id) || !flag || json_node_get_value_type(flag) != G_TYPE_BOOLEAN ||
        !null_field(message, "selection_expires_in_ms") || !ids || json_array_get_length(ids) ||
        !empty_array(message, "used_turns") || !empty_array(message, "used_compacted_turn_ids"))
        return;
    bool next_paused = json_node_get_boolean(flag);
    if (pending == Op::ImportStatus) {
        pending = Op::None;
        forget();
        if (channel->extended() && !channel->context().project_id.empty())
            imports()[channel] = next_id;
        if (!next_paused) {
            id = std::move(next_id);
            paused_ = false;
            pause();
            return;
        }
        status_ = "Conversation received. Resume to use it.";
    } else if (pending == Op::Clear) {
        if (next_id == id || paused_ != next_paused)
            return;
        ++generation_;
        status_ = "Conversation reset. Read-only history is unchanged.";
    } else {
        if ((!id.empty() && next_id != id) || (pending == Op::Pause) != next_paused)
            return;
        status_ = next_paused ? "Past exchanges will stay out of new requests."
                              : "Eva can include recent exchanges in your requests.";
    }
    pending = Op::None;
    forget_sources();
    id = std::move(next_id);
    paused_ = next_paused;
    auto &grants = imports();
    auto grant = grants.find(channel);
    history->confirmed = grant != grants.end() && grant->second == id;
    if (!history->confirmed && grant != grants.end())
        grants.erase(grant);
    history->paint();
}
void Conversation::receive_transfer(JsonObject *message) {
    auto state = field(message, "status");
    if (state == "exported") {
        auto value = field(message, "code");
        if (!valid_code(value))
            return;
        code_ = std::move(value);
        status_ = "One-use code ready. Keep this window open until the move finishes.";
    } else {
        if (!null_field(message, "code"))
            return;
        if (state == "imported") {
            imports().erase(channel);
            forget();
            pending = Op::ImportStatus;
            status_ = "Waiting for the imported conversation…";
            return;
        }
        if (state == "revoked")
            status_ = "Transfer code revoked.";
        else if (state == "transfer_destination_has_history")
            status_ = "This pane already has a conversation. Choose an empty pane or reset first.";
        else if (state == "transfer_already_here")
            status_ = "Enter this code in another window.";
        else if (state == "transfer_busy")
            status_ = "A request is in progress. Try again later.";
        else
            status_ = "Move unavailable. Check the code, project and task.";
        code_.clear();
    }
    pending = Op::None;
    tick();
    history->paint();
}
bool Conversation::observe(JsonObject *message, const string &turn) {
    if (!opened || !channel->active() || !message)
        return false;
    auto type = field(message, "type");
    if (type == "dialogue_history_withdrawn") {
        withdrawn = true;
        if (pending != Op::None)
            retired = exchange(pending, Op::None);
        forget();
        status_ = "History is hidden. Reopen the dialog after unlocking.";
        return true;
    }
    if (type != "operation_error" && !channel->context().matches(message))
        return false;
    if (retired != Op::None) {
        drain(retired, message);
        if (retired == Op::None && !withdrawn)
            pause();
        return true;
    }
    if (withdrawn)
        return false;
    if (type == "dialogue_history")
        return history->observe(message);
    if (type == "operation_error" && field(message, "operation") == "dialogue_history" && history_loading()) {
        history->clear("Working history unavailable.");
        return true;
    }
    if (type == "conversation_context" && !turn.empty() && !paused_ && ready() &&
        field(message, "turn_id") == turn && source_turn != turn && field(message, "conversation_id") == id &&
        null_field(message, "selection_expires_in_ms")) {
        auto *flag = json_object_get_member(message, "paused");
        if (!flag || json_node_get_value_type(flag) != G_TYPE_BOOLEAN || json_node_get_boolean(flag))
            return false;
        read_sources(message, turn);
        return true;
    }
    if ((!code_.empty() || pending == Op::Revoke || history->confirmed) && type == "conversation_transfer" &&
        field(message, "status") == "moved" && null_field(message, "code")) {
        imports().erase(channel);
        forget();
        if (pending != Op::None)
            retired = exchange(pending, Op::None);
        else
            pause();
        status_ = "Conversation moved. New questions here start separately.";
        return true;
    }
    if (!matches(pending, message))
        return false;
    if (type == "operation_error") {
        if (control(pending))
            forget();
        pending = Op::None;
        status_ = "Request unavailable. Check the session and reopen the dialog.";
        history->paint();
    } else if (type == "conversation_context")
        receive_control(message);
    else
        receive_transfer(message);
    return true;
}
} // namespace eva_dialogue_detail
} // namespace temper
