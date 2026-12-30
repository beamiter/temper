#include "eva_channel.hpp"
#include <cassert>
using namespace temper;

int main() {
    gtk_init();
    EvaContext ctx{"temper-host", "pane-id", "", 4};
    auto message = [](const EvaContext &c) {
        auto *o = json_object_new();
        json_object_set_object_member(o, "context", c.encode());
        return o;
    };
    g_autoptr(JsonObject) frame = message(ctx);
    assert(ctx.matches(frame));
    auto *c = json_object_get_object_member(frame, "context");
    json_object_set_string_member(c, "project_id", "one");
    assert(!ctx.matches(frame));
    ctx.project_id = "one";
    assert(ctx.matches(frame));
    json_object_set_double_member(c, "revision", 4.);
    assert(!ctx.matches(frame));
    json_object_set_int_member(c, "revision", 4);
    json_object_set_string_member(c, "task_id", "another");
    assert(!ctx.matches(frame));
    ctx.task_id = "another";
    assert(ctx.matches(frame));
    ctx.task_id.clear();
    json_object_remove_member(c, "task_id");
    assert(!ctx.matches(frame));
    json_object_set_null_member(c, "task_id");
    assert(ctx.matches(frame));
    int sent = 0, delivered = 0;
    auto channel = std::make_shared<EvaChannel>(ctx, [&](JsonObject *o) {
        assert(ctx.matches(o));
        ++sent;
        return true;
    });
    auto *first = GTK_WINDOW(gtk_window_new());
    auto *last = GTK_WINDOW(gtk_window_new());
    gtk_window_present(first);
    gtk_window_present(last);
    channel->listen(first, [&](JsonObject *) {
        ++delivered;
        gtk_window_destroy(first);
    });
    channel->listen(last, [&](JsonObject *) { ++delivered; });
    assert(channel->send(message(ctx)));
    auto stale = ctx;
    ++stale.revision;
    g_autoptr(JsonObject) old = message(stale);
    assert(!channel->send(json_object_ref(old)));
    channel->receive(old);
    assert(!delivered);
    channel->receive(frame);
    assert(delivered == 2);
    channel->receive(frame);
    assert(delivered == 3);
    channel->invalidate();
    assert(!g_list_model_get_n_items(gtk_window_get_toplevels()));
    channel->receive(frame);
    assert(!channel->active() && !channel->send(message(ctx)));
    assert(delivered == 3 && sent == 1);
}
