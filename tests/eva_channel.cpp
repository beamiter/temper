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
    for (auto count : {10, 16, 20, 24}) {
        bool actions = count == 24;
        int requests = 0, replies = 0;
        EvaChannel bound(
            ctx,
            [&](JsonObject *o) {
                assert(ctx.matches(o));
                ++requests;
                return true;
            },
            count >= 16, count >= 20, actions);
        auto *dialog = GTK_WINDOW(gtk_window_new());
        gtk_window_present(dialog);
        bound.listen(dialog, [&](JsonObject *) { ++replies; });
        assert(bound.reports() == (count >= 20) && bound.plan_actions() == actions);
        auto request = [&](const char *kind, bool supported) {
            assert(bound.send(packet(kind, ctx)) == supported);
            assert(!bound.send(packet(kind, stale)));
            g_autoptr(JsonObject) wrong_way = packet(kind, ctx);
            bound.receive(wrong_way);
            json_object_remove_member(wrong_way, "context");
            assert(!bound.send(json_object_ref(wrong_way)));
        };
        for (auto kind : {"plan_select_reviewed", "plan_approve_selected"})
            request(kind, true);
        for (auto kind : {"plan_prepare_node", "plan_repair_proof_read", "plan_repair_propose_reviewed"})
            request(kind, actions);
        for (auto kind : {"plan_repair_propose", "plan_select", "plan_repair_future"})
            request(kind, false);
        assert(!replies && requests == (actions ? 5 : 2));
        auto response = [&](const char *kind, bool supported) {
            g_autoptr(JsonObject) reply = packet(kind, ctx);
            assert(!bound.send(json_object_ref(reply)));
            auto expected = replies + int(supported);
            bound.receive(reply);
            assert(replies == expected);
            for (auto context : {stale, EvaContext{"other", "pane-id", "one", 4},
                                 EvaContext{"temper-host", "other", "one", 4},
                                 EvaContext{"temper-host", "pane-id", "other", 4},
                                 EvaContext{"temper-host", "pane-id", "one", 4, "task"}}) {
                g_autoptr(JsonObject) old = packet(kind, context);
                bound.receive(old);
            }
            json_object_remove_member(reply, "context");
            bound.receive(reply);
            assert(replies == expected);
        };
        for (auto kind : {"plan_selection_result", "plan_approval_result"})
            response(kind, true);
        for (auto kind : {"plan_node_preparation_result", "plan_repair_proof_page"})
            response(kind, actions);
        assert(replies == (actions ? 4 : 2));
        assert(bound.send(packet("plan_catalog", ctx)) && bound.send(packet("plan_retire", ctx)));
        assert(requests == (actions ? 7 : 4));
        bound.invalidate();
        assert(!bound.plan_actions() && !bound.send(packet("plan_prepare_node", ctx)));
        assert(!bound.send(packet("plan_approve_selected", ctx)));
    }
    for (auto invalid :
         {EvaContext{"temper-host", "pane-id", "", 4}, EvaContext{"temper-host", "pane-id", "one", 0},
          EvaContext{"temper-host", "pane-id", "bad project", 4}}) {
        EvaChannel no_scope(invalid, [](JsonObject *) { return true; }, true, true, true);
        assert(!no_scope.send(packet("plan_prepare_node", invalid)));
        assert(!no_scope.send(packet("plan_select_reviewed", invalid)));
        assert(!no_scope.send(packet("plan_approve_selected", invalid)));
        auto *dialog = GTK_WINDOW(gtk_window_new());
        gtk_window_present(dialog);
        no_scope.listen(dialog, [](JsonObject *) { assert(false); });
        for (auto kind : {"plan_selection_result", "plan_approval_result"}) {
            g_autoptr(JsonObject) reply = packet(kind, invalid);
            no_scope.receive(reply);
        }
    }
    EvaChannel previous(ctx, [](JsonObject *) { return true; }, true, false, true);
    assert(!previous.plan_actions());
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
            assert(bound.reports() == reports && !bound.plan_actions());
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
