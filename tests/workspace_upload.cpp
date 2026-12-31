#include "eva_materials.hpp"
#include "workspace_context.hpp"
#include <cassert>
#include <stdexcept>

namespace {
using namespace std;
using namespace temper;
using namespace temper::materials;
using workspace::Context;
const EvaContext project{"host", "pane", "mission:demo", 5};
const string uuid = "81928119-c4a7-4d65-9612-d9ff607a4a18";
const Context saved{{project.project_id, R"(jterm:task:v1:["host","forge:/fixture/配置",")" + uuid + R"("])",
                     uuid, "run-local", 33, 11, "/fixture/repository"},
                    "/fixture/directory",
                    9007199254740993LL,
                    {"目标", "Completed work", "Remaining work", "Local only"},
                    {{"my-source:7", "ConversationExcerpt", "证据", "<body>\n\t原文",
                      R"(jterm:cli:v1:["Claude","host","/fixture/用户","session"])", R"(external:event "7")",
                      "source revision / 一", true},
                     {"owner.3", "Diff", "Saved patch", "+new", {}, {}, {}, false}}};

string field(JsonObject *o, const char *key) {
    return json_object_get_string_member(o, key);
}

void check_packet(const Context &c, const string &wire) {
    g_autoptr(JsonNode) node = json_from_string(wire.c_str(), nullptr);
    assert(node && JSON_NODE_HOLDS_OBJECT(node));
    auto *root = json_node_get_object(node);
    // The cwd, repository, run, project revision and sequence are local checks.
    assert(json_object_get_size(root) == 9 && json_object_get_int_member(root, "schema_version") == 1);
    assert(field(root, "project_id") == c.task.project && field(root, "conversation") == c.task.conversation);
    assert(json_object_get_int_member(root, "revision") == c.revision);
    for (size_t i = 0; i < fields.size(); ++i)
        assert(field(root, fields[i]) == c.notes[i]);
    auto *items = json_object_get_array_member(root, "materials");
    assert(json_array_get_length(items) == c.materials.size());
    for (size_t i = 0; i < c.materials.size(); ++i) {
        auto *item = json_array_get_object_element(items, i);
        const auto &m = c.materials[i];
        assert(json_object_get_size(item) == 6 && field(item, "id") == m.id && field(item, "kind") == m.kind);
        assert(field(item, "text") == m.text && field(item, "label") == m.label);
        assert(json_object_get_boolean_member(item, "truncated") == m.truncated);
        if (m.conversation.empty()) {
            assert(JSON_NODE_HOLDS_NULL(json_object_get_member(item, "source")));
        } else {
            auto *src = json_object_get_object_member(item, "source");
            assert(json_object_get_size(src) == 3 && field(src, "conversation") == m.conversation &&
                   field(src, "event_id") == m.event_id && field(src, "revision") == m.revision);
        }
    }
    try {
        Packet::decode(wire, c.task.project);
        assert(false);
    } catch (const runtime_error &) {
        // Saved Workspace receipts must never become editable local packets.
    }
}

void review(EvaContext scope) {
    auto c = saved;
    c.materials[0].text += string(4096, 'x') + "🌿";
    const auto preview = workspace_preview(c);
    auto visible = [&](const string &s) { assert(preview.find(s) != string::npos); };
    for (const auto &s :
         {c.task.project, c.task.task_id, c.task.run_id, c.task.conversation, c.task.repository, c.cwd,
          to_string(c.revision), to_string(c.task.project_revision), to_string(c.task.source_sequence)})
        visible(s);
    visible("Partial");
    visible("Authored material");
    size_t bytes = 0;
    for (const auto &s : c.notes) {
        visible(s);
        bytes += s.size();
    }
    for (const auto &m : c.materials) {
        for (const auto &s : {m.id, m.kind, m.label, m.text, m.conversation, m.event_id, m.revision})
            visible(s);
        bytes += m.label.size() + m.text.size();
    }
    shared_ptr<JsonObject> last;
    auto channel = make_shared<EvaChannel>(scope, [&](JsonObject *o) {
        assert(scope.matches(o));
        last.reset(json_object_ref(o), json_object_unref);
        return true;
    });
    Upload u(channel);
    assert(u.begin_workspace(c) && !u.ready() && !u.begin_workspace(c));
    auto *begin = last.get();
    assert(field(begin, "type") == "workspace_context_begin" &&
           field(begin, "conversation") == c.task.conversation);
    assert(json_object_get_int_member(begin, "revision") == c.revision);
    auto size = json_object_get_int_member(begin, "bytes");
    auto packet = field(begin, "packet_id"), digest = field(begin, "digest");
    auto reply = [&](const char *type) {
        auto *o = json_object_new();
        json_object_set_object_member(o, "context", scope.encode());
        json_object_set_string_member(o, "type", type);
        json_object_set_string_member(o, "packet_id", packet.c_str());
        return o;
    };
    string wire;
    for (int i = 0;; ++i) {
        g_autoptr(JsonObject) ack = reply("workspace_context_progress");
        json_object_set_int_member(ack, "next_index", i);
        json_object_set_int_member(ack, "received_bytes", wire.size());
        assert(u.observe(ack) && !u.ready());
        if (field(last.get(), "type") == "workspace_context_review")
            break;
        assert(field(last.get(), "type") == "workspace_context_chunk");
        auto part = field(last.get(), "text");
        assert(!part.empty() && part.size() <= 4096 && g_utf8_validate(part.data(), part.size(), nullptr));
        wire += part;
        assert(int64_t(wire.size()) <= size);
    }
    g_autofree char *expected = g_compute_checksum_for_string(G_CHECKSUM_SHA256, wire.data(), wire.size());
    assert(digest == expected && int64_t(wire.size()) == size);
    check_packet(c, wire);
    g_autoptr(JsonObject) receipt = reply("workspace_context_review");
    json_object_set_string_member(receipt, "review_id", "review");
    json_object_set_string_member(receipt, "conversation", c.task.conversation.c_str());
    json_object_set_string_member(receipt, "digest", digest.c_str());
    json_object_set_int_member(receipt, "revision", c.revision);
    json_object_set_int_member(receipt, "material_count", c.materials.size());
    json_object_set_int_member(receipt, "text_bytes", bytes);
    assert(u.observe(receipt) && u.ready());
    g_autoptr(JsonObject) turn = json_object_new();
    json_object_set_object_member(turn, "context", scope.encode());
    auto stale = scope;
    stale.revision++;
    assert(!u.authorize(turn, stale) && u.authorize(turn, scope) && !u.authorize(turn, scope));
    assert(field(turn, "type") == "dialogue_start_workspace" && field(turn, "packet_id") == packet);
    assert(u.begin_workspace(c) && !u.observe(receipt) && !u.ready());
    u.cancel();
    assert(!u.busy() && field(last.get(), "type") == "workspace_context_cancel");
}

void bounds() {
    int sent = 0;
    auto send = [&](JsonObject *) {
        ++sent;
        return true;
    };
    for (auto task : {string("shell-") + uuid, string("00000000-0000-0000-0000-000000000001")}) {
        auto other = project;
        other.task_id = task;
        assert(!Upload(make_shared<EvaChannel>(other, send)).begin_workspace(saved));
    }
    auto other = project;
    other.project_id = "another";
    assert(!Upload(make_shared<EvaChannel>(other, send)).begin_workspace(saved));
    assert(!Upload(make_shared<EvaChannel>(project, send, false)).begin_workspace(saved));
    auto channel = make_shared<EvaChannel>(project, send);
    Upload u(channel);
    auto reject = [&](auto edit) {
        auto c = saved;
        edit(c, c.materials[0]);
        try {
            workspace_preview(c);
            assert(false);
        } catch (const runtime_error &) {
        }
        assert(!u.begin_workspace(c) && !u.busy() && !u.status().empty() && sent == 0);
    };
    reject([](auto &c, auto &) { c.revision = 0; });
    reject([](auto &c, auto &) { c.task.task_id = "shell-1"; });
    reject([](auto &c, auto &) { c.task.conversation.assign(32769, 'x'); });
    reject([](auto &c, auto &) { c.notes[0].assign(max_bytes, 'x'); });
    reject([](auto &c, auto &) { c.materials.resize(17); });
    reject([](auto &, auto &m) { m.id = "owner.3"; });
    reject([](auto &, auto &m) { m.kind = "unknown"; });
    reject([](auto &, auto &m) { m.label.assign(257, 'x'); });
    reject([](auto &, auto &m) { m.event_id.clear(); });
    reject([](auto &, auto &m) { m.event_id.assign(513, 'x'); });
    reject([](auto &, auto &m) { m.revision.assign(257, 'x'); });
    reject([](auto &, auto &m) { m.conversation.assign(32769, 'x'); });
    reject([](auto &, auto &m) { m.conversation.clear(); });
    reject([](auto &, auto &m) { m.text = "prefix\u202ehidden"; });
    reject([](auto &, auto &m) { m.text = string("a\0b", 3); });
    reject([](auto &, auto &m) { m.text = "\xff"; });
    reject([](auto &c, auto &m) {
        auto item = m;
        item.conversation.assign(32768, 'x');
        c.materials.assign(16, item);
        for (size_t i = 0; i < c.materials.size(); ++i)
            c.materials[i].id = to_string(i);
    });
    auto c = saved;
    c.notes = {};
    c.materials.resize(1);
    auto &m = c.materials[0];
    m.conversation.assign(32768, 'x');
    m.event_id.assign(512, 'e');
    m.revision.assign(256, 'r');
    m.label.assign(256, 'l');
    m.text.assign(max_bytes - m.label.size(), 'x');
    assert(!workspace_preview(c).empty() && u.begin_workspace(c));
    channel->invalidate();
    assert(u.expire() && !u.begin_workspace(c));
}
} // namespace

int main() {
    bounds();
    review(project);
    auto bound = project;
    bound.task_id = uuid;
    review(bound);
}
