#include "eva_conversation.hpp"
#include <algorithm>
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
Conversation::Conversation(shared_ptr<EvaChannel> c) : channel(std::move(c)) {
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
    if (channel->send(o))
        return true;
    pending = Op::None;
    if (control(op))
        forget();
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
    if (type == "conversation_context" && !turn.empty() && !paused_ && ready() &&
        field(message, "turn_id") == turn && source_turn != turn && field(message, "conversation_id") == id &&
        null_field(message, "selection_expires_in_ms")) {
        auto *flag = json_object_get_member(message, "paused");
        if (!flag || json_node_get_value_type(flag) != G_TYPE_BOOLEAN || json_node_get_boolean(flag))
            return false;
        read_sources(message, turn);
        return true;
    }
    if ((!code_.empty() || pending == Op::Revoke) && type == "conversation_transfer" &&
        field(message, "status") == "moved" && null_field(message, "code")) {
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
    } else if (type == "conversation_context")
        receive_control(message);
    else
        receive_transfer(message);
    return true;
}
} // namespace eva_dialogue_detail
} // namespace temper
