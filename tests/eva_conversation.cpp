// Private, in-memory protocol fixtures. No sockets or credentials.
#include "eva_conversation.hpp"
#include <cassert>

using namespace std;
using namespace temper;
using eva_dialogue_detail::Conversation;
namespace {
const EvaContext ctx{"host", "pane", "project", 7, "task"};
const string first(32, 'a'), second(32, 'b'), code(32, 'f');
using Object = shared_ptr<JsonObject>;
string field(JsonObject *o, const char *key) {
    return json_object_get_string_member(o, key);
}
Object reply(const char *type, const EvaContext &context = ctx) {
    auto o = Object(json_object_new(), json_object_unref);
    json_object_set_string_member(o.get(), "type", type);
    json_object_set_object_member(o.get(), "context", context.encode());
    return o;
}
Object control(bool paused, const string &id = first) {
    auto o = reply("conversation_context");
    json_object_set_string_member(o.get(), "conversation_id", id.c_str());
    json_object_set_boolean_member(o.get(), "paused", paused);
    json_object_set_null_member(o.get(), "selection_expires_in_ms");
    json_object_set_null_member(o.get(), "turn_id");
    json_object_set_array_member(o.get(), "used_turn_ids", json_array_new());
    return o;
}
Object transfer(const char *status, const string &value = {}) {
    auto o = reply("conversation_transfer");
    json_object_set_string_member(o.get(), "status", status);
    if (value.empty())
        json_object_set_null_member(o.get(), "code");
    else
        json_object_set_string_member(o.get(), "code", value.c_str());
    return o;
}
Object sources(size_t n = 1, size_t bytes = 12) {
    auto o = control(false);
    json_object_set_string_member(o.get(), "turn_id", "current");
    auto *items = json_array_new();
    for (size_t i = 0; i < n; ++i) {
        auto id = "prior-" + to_string(i);
        json_array_add_string_element(json_object_get_array_member(o.get(), "used_turn_ids"), id.c_str());
        auto *entry = json_object_new();
        json_object_set_string_member(entry, "turn_id", id.c_str());
        json_object_set_string_member(entry, "user", string(bytes, 'Q').c_str());
        json_object_set_string_member(entry, "assistant", "response");
        json_array_add_object_element(items, entry);
    }
    json_object_set_array_member(o.get(), "used_turns", items);
    return o;
}
struct Fixture {
    vector<Object> sent;
    shared_ptr<EvaChannel> channel;
    Conversation c;
    explicit Fixture(EvaContext context = ctx)
        : channel(make_shared<EvaChannel>(context,
                                          [&](JsonObject *o) {
                                              assert(channel->context().matches(o));
                                              sent.emplace_back(json_object_ref(o), json_object_unref);
                                              return true;
                                          })),
          c(channel) {}
    void receive(const Object &o, const string &turn = {}) {
        eva_conversation_observe(channel, o.get());
        c.observe(o.get(), turn);
    }
    void last(const string &type, const string &value = {}) {
        auto *request = sent.back().get();
        assert(field(request, "type") == type && json_object_get_size(request) == (value.empty() ? 2u : 3u));
        if (!value.empty())
            assert(field(request, type == "conversation_control" ? "action" : "code") == value);
    }
    void open() {
        c.open();
        last("conversation_control", "pause");
        assert(c.busy() && !c.ready());
        receive(control(true));
        assert(c.ready() && c.paused());
    }
};
void controls() {
    Fixture f;
    auto &c = f.c;
    c.open();
    c.open();
    c.resume();
    c.reset();
    c.offer();
    c.claim(code);
    assert(f.sent.size() == 1);
    auto wrong = control(true);
    json_object_set_int_member(json_object_get_object_member(wrong.get(), "context"), "revision", 8);
    f.receive(wrong);
    f.receive(control(false));
    f.receive(sources());
    f.receive(control(true, ""));
    auto grant = control(true);
    json_object_set_int_member(grant.get(), "selection_expires_in_ms", 1000);
    f.receive(grant);
    assert(c.busy() && !c.ready());
    f.receive(control(true));
    assert(c.ready() && c.paused());
    c.resume();
    f.last("conversation_control", "resume");
    f.receive(control(false, second));
    assert(!c.ready());
    f.receive(control(false));
    assert(c.ready() && !c.paused());
    f.receive(sources(), "late");
    f.receive(sources(7), "current");
    f.receive(sources(1, 8192), "current");
    auto swapped = sources(2);
    auto *items = json_object_get_array_member(swapped.get(), "used_turns");
    json_object_set_string_member(json_array_get_object_element(items, 0), "turn_id", "prior-1");
    f.receive(swapped, "current");
    auto old = sources();
    json_object_set_string_member(old.get(), "conversation_id", second.c_str());
    f.receive(old, "current");
    assert(c.sources().empty());
    f.receive(sources(6), "current");
    assert(c.count() == 6 && c.sources().find("response") != string::npos);
    f.receive(sources(), "current");
    assert(c.count() == 6);
    c.pause();
    f.last("conversation_control", "pause");
    assert(c.sources().empty() && !c.ready());
    f.receive(control(true));
    c.reset();
    f.last("conversation_control", "clear");
    f.receive(control(true));
    assert(!c.ready());
    f.receive(control(true, second));
    assert(c.ready() && c.paused());
    c.close();
    assert(!c.ready() && c.sources().empty());
}
void moves() {
    Fixture f;
    auto &c = f.c;
    f.open();
    for (auto invalid : {string(31, 'a'), string(32, 'F'), string(33, '0'), string(32, ' ')})
        c.claim(invalid);
    assert(f.sent.size() == 1);
    c.offer();
    c.offer();
    f.last("conversation_transfer_export");
    f.receive(transfer("imported"));
    f.receive(transfer("exported", "unsafe"));
    assert(c.code().empty() && c.busy());
    f.receive(transfer("exported", code));
    assert(!c.busy() && c.code() == code && !c.ready());
    c.revoke();
    f.last("conversation_transfer_revoke");
    f.receive(transfer("revoked"));
    assert(c.ready() && c.code().empty());
    c.claim(code);
    f.last("conversation_transfer_import", code);
    f.receive(transfer("transfer_destination_has_history"));
    assert(c.ready());
    c.claim(code);
    f.receive(transfer("imported"));
    assert(!c.ready());
    f.receive(control(false, second));
    f.last("conversation_control", "pause");
    assert(!c.ready());
    f.receive(control(true, first));
    assert(!c.ready());
    f.receive(control(true, second));
    assert(c.ready() && c.paused());
    c.offer();
    f.receive(transfer("exported", code));
    f.receive(transfer("moved"));
    assert(!c.ready() && c.code().empty());
    f.last("conversation_control", "pause");
    f.receive(control(true, first));
    assert(c.ready() && c.paused());
    c.offer();
    f.receive(transfer("exported", code));
    c.close();
    f.last("conversation_transfer_revoke");
    assert(!c.ready() && c.code().empty());
    f.receive(transfer("revoked"));
    f.open();
    auto empty = ctx;
    empty.project_id.clear();
    Fixture unscoped(empty);
    unscoped.c.open();
    auto answer = control(true);
    json_object_set_object_member(answer.get(), "context", empty.encode());
    unscoped.receive(answer);
    assert(unscoped.c.ready());
    unscoped.c.offer();
    unscoped.c.claim(code);
    assert(unscoped.sent.size() == 1);
}
void stale() {
    Fixture f;
    f.c.open();
    f.c.close();
    f.c.open();
    assert(!f.c.ready() && f.sent.size() == 1);
    f.receive(control(true));
    assert(!f.c.ready() && f.sent.size() == 2);
    f.receive(control(true));
    assert(f.c.ready());
    f.c.claim(code);
    f.c.close();
    f.receive(transfer("imported"));
    f.c.open();
    assert(!f.c.ready() && f.sent.size() == 3);
    f.receive(control(true, second));
    assert(!f.c.ready() && f.sent.size() == 4);
    f.receive(control(true, second));
    assert(f.c.ready());
    f.c.offer();
    f.c.close();
    f.last("conversation_transfer_revoke");
    f.c.open();
    f.receive(transfer("exported", code));
    assert(!f.c.ready() && f.c.code().empty());
    f.receive(transfer("revoked"));
    f.last("conversation_control", "pause");
    assert(!f.c.ready());
    f.receive(control(true));
    assert(f.c.ready());
    f.c.resume();
    f.receive(control(false));
    f.receive(sources(), "current");
    assert(f.c.count() == 1);
    f.c.pause();
    f.receive(reply("dialogue_history_withdrawn"));
    auto sent = f.sent.size();
    f.receive(control(true));
    f.c.resume();
    assert(f.sent.size() == sent);
    assert(!f.c.ready() && !f.c.count() && f.c.sources().empty());
    f.channel->invalidate();
    f.c.close();
    assert(!f.c.ready());
}
} // namespace
int main() {
    controls();
    moves();
    stale();
}
