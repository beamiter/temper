#include "eva_materials.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace {
using namespace std;
using namespace temper;
using namespace temper::materials;
namespace fs = std::filesystem;
const EvaContext ctx{"host", "pane", "project", 7, "task"};
const Packet sample{"project", "review", 2, {"目标", "", "", "local"}, {{"Log", "日志", "marker"}}};

void rejects(auto check) {
    try {
        check();
    } catch (const runtime_error &) {
        return;
    }
    assert(false);
}

void limits(const fs::path &root) {
    auto p = sample;
    auto wire = p.encode();
    assert(Packet::decode(wire, p.project) == p);
    rejects([&] { Packet::decode(wire, "other"); });
    rejects([&] { Packet::decode(wire.substr(0, 1) + "\"extra\":true," + wire.substr(1), p.project); });
    p.items[0].label.assign(256, 'x');
    p.items[0].text.append(max_bytes - p.bytes(), 'a');
    assert(p.bytes() == 65536 && Packet::decode(p.encode(), p.project) == p);
    p.notes[1] = "x";
    rejects([&] { p.encode(); });
    p = sample;
    p.items[0].label.assign(257, 'x');
    rejects([&] { p.encode(); });
    p = sample;
    p.items.resize(max_items, sample.items.front());
    assert(Packet::decode(p.encode(), p.project) == p);
    p.items.push_back(sample.items.front());
    rejects([&] { p.encode(); });
    auto path = root / "excerpt";
    ofstream(path) << string(1 << 20, 'a');
    assert(read_excerpt(path.string()).size() == (1 << 20));
    ofstream(path, ios::app) << 'x';
    rejects([&] { read_excerpt(path.string()); });
    p = sample;
    for (const auto &bad : {string("a\0b", 3), string("\xf0\x9f"), string("\u202e"), string("\x1b")}) {
        ofstream(path) << bad;
        p.notes[0] = bad;
        rejects([&] { p.encode(); });
        rejects([&] { read_excerpt(path.string()); });
    }
    ofstream(path) << "safe";
    fs::create_symlink(path, root / "link");
    rejects([&] { read_excerpt((root / "link").string()); });
}

void storage(const fs::path &root) {
    Store a(ctx), b(ctx);
    a.save(sample);
    auto dir = root / "temper/materials";
    auto file = fs::directory_iterator(dir)->path();
    for (auto &path : {dir, file}) {
        assert((fs::status(path).permissions() & (fs::perms::group_all | fs::perms::others_all)) ==
               fs::perms::none);
        fs::permissions(path, fs::perms::group_read, fs::perm_options::add);
        rejects([&] { b.load(); });
        fs::permissions(path, fs::perms::group_read, fs::perm_options::remove);
    }
    auto other = ctx;
    other.task_id = "other";
    rejects([&] { Store(other).load(); });
    rejects([&] { b.save(sample); });
    assert(b.load() == sample);
    auto changed = sample;
    ++changed.revision;
    a.save(changed);
    a.verify();
    rejects([&] { b.verify(); });
    rejects([&] { b.save(sample); });
    rejects([&] { b.remove(); });
    assert(b.load() == changed);
    b.remove();
    assert(!fs::exists(file));
    rejects([&] { a.save(sample); });
}

using Object = shared_ptr<JsonObject>;
string field(const Object &o, const char *key) {
    return json_object_get_string_member(o.get(), key);
}
void upload() {
    Object last;
    auto channel = make_shared<EvaChannel>(ctx, [&](JsonObject *o) {
        assert(ctx.matches(o));
        last = Object(json_object_ref(o), json_object_unref);
        return true;
    });
    Upload u(channel);
    Upload legacy(make_shared<EvaChannel>(ctx, [](JsonObject *) { return true; }, false));
    assert(!legacy.begin(sample));
    auto reply = [&](const char *type) {
        Object o(json_object_new(), json_object_unref);
        json_object_set_string_member(o.get(), "type", type);
        json_object_set_object_member(o.get(), "context", ctx.encode());
        json_object_set_string_member(o.get(), "packet_id", field(last, "packet_id").c_str());
        return o;
    };
    auto review = [&](const Packet &p) {
        assert(u.begin(p) && !u.begin(p) && !u.ready());
        auto wire = p.encode();
        g_autofree char *digest = g_compute_checksum_for_string(G_CHECKSUM_SHA256, wire.data(), wire.size());
        assert(field(last, "type") == "workspace_context_begin" && field(last, "digest") == digest);
        assert(json_object_get_int_member(last.get(), "bytes") == gint64(wire.size()));
        string joined;
        for (int i = 0;; ++i) {
            auto ack = reply("workspace_context_progress");
            json_object_set_int_member(ack.get(), "next_index", i);
            json_object_set_int_member(ack.get(), "received_bytes", joined.size());
            assert(u.observe(ack.get()) && !u.ready());
            if (field(last, "type") == "workspace_context_review")
                break;
            assert(field(last, "type") == "workspace_context_chunk" &&
                   json_object_get_int_member(last.get(), "index") == i);
            auto part = field(last, "text");
            assert(!part.empty() && part.size() <= 4096 &&
                   g_utf8_validate(part.data(), part.size(), nullptr));
            joined += part;
            assert(joined.size() <= wire.size());
        }
        assert(joined == wire);
        auto receipt = reply("workspace_context_review");
        json_object_set_string_member(receipt.get(), "conversation", p.conversation.c_str());
        json_object_set_int_member(receipt.get(), "revision", p.revision);
        json_object_set_string_member(receipt.get(), "review_id", "review-1");
        json_object_set_string_member(receipt.get(), "digest", digest);
        json_object_set_int_member(receipt.get(), "material_count", p.items.size());
        json_object_set_int_member(receipt.get(), "text_bytes", p.bytes());
        return receipt;
    };
    auto p = sample;
    // The first byte of a four-byte character lands at the end of chunk zero.
    p.items[0].text = string(4095 - p.encode().find("marker"), 'x') + "🌿" + string(4096, 'y');
    assert(p.encode().find("🌿") == 4095);
    auto receipt = review(p);
    auto turn = reply("dialogue_start");
    json_object_remove_member(turn.get(), "packet_id");
    assert(!u.authorize(turn.get(), ctx));
    assert(u.observe(receipt.get()) && u.ready());
    auto stale = ctx;
    ++stale.revision;
    assert(!u.authorize(turn.get(), stale));
    assert(u.authorize(turn.get(), ctx) && !u.authorize(turn.get(), ctx));
    assert(field(turn, "type") == "dialogue_start_workspace");
    for (auto *key : {"review_id", "packet_id", "digest"})
        assert(field(turn, key) == field(receipt, key));
    auto next = review(sample);
    assert(!u.observe(receipt.get()) && !u.ready());
    json_object_set_object_member(next.get(), "context", stale.encode());
    assert(!u.observe(next.get()) && !u.ready());
    json_object_set_object_member(next.get(), "context", ctx.encode());
    assert(u.observe(next.get()) && u.ready());
    assert(u.expire(G_MAXINT64) && !u.ready() && field(last, "type") == "workspace_context_cancel");
    for (auto *key : {"digest", "conversation", "review_id", "revision", "material_count", "text_bytes"}) {
        auto bad = review(sample);
        if (json_node_get_value_type(json_object_get_member(bad.get(), key)) == G_TYPE_INT64)
            json_object_set_int_member(bad.get(), key, json_object_get_int_member(bad.get(), key) + 1);
        else
            json_object_set_string_member(bad.get(), key,
                                          string_view(key) == "review_id" ? "invalid receipt"
                                                                          : string(64, '0').c_str());
        assert(u.observe(bad.get()) && !u.busy() && field(last, "type") == "workspace_context_cancel");
    }
    auto replay = review(sample);
    assert(u.observe(replay.get()) && u.observe(replay.get()) && !u.busy());
    assert(u.begin(sample));
    auto ack = reply("workspace_context_progress");
    json_object_set_int_member(ack.get(), "next_index", 0);
    json_object_set_int_member(ack.get(), "received_bytes", 0);
    assert(u.observe(ack.get()) && u.observe(ack.get()) && !u.busy());
    auto late = review(sample);
    assert(u.observe(reply("dialogue_history_withdrawn").get()) && !u.observe(late.get()) && !u.busy());
    assert(u.begin(sample));
    channel->invalidate();
    assert(u.expire() && !u.busy() && !u.begin(sample));
}
} // namespace

int main() {
    g_autofree char *dir = g_dir_make_tmp("temper-materials-XXXXXX", nullptr);
    if (!dir || !g_setenv("XDG_DATA_HOME", dir, true) || g_strcmp0(dir, g_get_user_data_dir()))
        return 1;
    limits(dir);
    storage(dir);
    upload();
    std::filesystem::remove_all(dir);
}
