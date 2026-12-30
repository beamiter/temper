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

    auto packet = [&](const char *type, const EvaContext &context) {
        auto *o = message(context);
        json_object_set_string_member(o, "type", type);
        return o;
    };
    for (bool extended : {false, true})
        for (bool requested : {false, true}) {
            bool reports = extended && requested;
            sent = delivered = 0;
            EvaChannel bound(
                ctx,
                [&](JsonObject *o) {
                    assert(ctx.matches(o));
                    ++sent;
                    return true;
                },
                extended, requested);
            assert(bound.reports() == reports);
            auto *dialog = GTK_WINDOW(gtk_window_new());
            gtk_window_present(dialog);
            bound.listen(dialog, [&](JsonObject *o) {
                assert(ctx.matches(o));
                assert(std::string_view(json_object_get_string_member(o, "type")) ==
                       "retained_plan_report_released");
                ++delivered;
            });
            assert(bound.send(packet("plan_retire", ctx)));
            assert(bound.send(packet("plan_retire_retaining_report", ctx)) == reports);
            assert(bound.send(packet("plan_report_catalog", ctx)) == reports);
            assert(!bound.send(packet("plan_report_recovery_claim", stale)));
            assert(!bound.send(packet("plan_report_procedure_review", ctx)));
            assert(!bound.send(packet("plan_report_page", ctx)));
            auto *incomplete = packet("plan_report_seal", ctx);
            json_object_remove_member(incomplete, "context");
            assert(!bound.send(incomplete));
            assert(sent == (reports ? 3 : 1));
            g_autoptr(JsonObject) released = packet("retained_plan_report_released", ctx);
            g_autoptr(JsonObject) older = packet("retained_plan_report_released", stale);
            bound.receive(older);
            json_object_remove_member(older, "context");
            bound.receive(older);
            g_autoptr(JsonObject) wrong_direction = packet("plan_report_release", ctx);
            bound.receive(wrong_direction);
            assert(!delivered);
            bound.receive(released);
            assert(delivered == int(reports));
            bound.invalidate();
            assert(!bound.reports() && !bound.send(packet("plan_report_read", ctx)));
            bound.receive(released);
            assert(delivered == int(reports));
            assert(!g_list_model_get_n_items(gtk_window_get_toplevels()));
        }
    EvaChannel reports(ctx, [](JsonObject *) { return true; }, true, true);
    auto *dialog = GTK_WINDOW(gtk_window_new());
    gtk_window_present(dialog);
    int calls = 0, seen = 0;
    reports.listen(dialog, [&](JsonObject *) { ++seen; });
    reports.drain_report([&](JsonObject *o) {
        ++calls;
        return std::string_view(json_object_get_string_member(o, "type")) == "plan_report_release_result";
    });
    reports.drain_report([](JsonObject *) {
        assert(false);
        return false;
    });
    g_autoptr(JsonObject) stale_result = packet("plan_report_release_result", stale);
    g_autoptr(JsonObject) released = packet("retained_plan_report_released", ctx);
    g_autoptr(JsonObject) page = packet("plan_report_catalog_page", ctx);
    g_autoptr(JsonObject) result = packet("plan_report_release_result", ctx);
    reports.receive(stale_result);
    reports.receive(released);
    assert(!calls && seen == 1 && reports.report_draining());
    reports.receive(page);
    assert(calls == 1 && seen == 2 && reports.report_draining());
    reports.receive(result);
    assert(calls == 2 && seen == 2 && !reports.report_draining());
    reports.receive(result);
    assert(calls == 2 && seen == 3);
    reports.drain_report([](JsonObject *) { return true; });
    reports.invalidate();
    reports.drain_report([](JsonObject *) { return true; });
    assert(!reports.report_draining() && !g_list_model_get_n_items(gtk_window_get_toplevels()));
}
