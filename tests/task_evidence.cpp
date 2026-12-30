#include "task_evidence.hpp"

#include <cassert>
#include <filesystem>
#include <iostream>

namespace {
using namespace std;
using namespace temper;
using namespace task_evidence;
namespace fs = std::filesystem;

void excerpts() {
    Origin origin{"Check changes", "local-123", 3};
    Log log;
    assert(validation(origin, log, TaskCheck::Failed, "").text.empty());
    log.finish();
    assert(validation(origin, log, TaskCheck::Failed, "").text.empty());
    log.bytes = "failed: 文件";
    auto first = validation(origin, log, TaskCheck::Failed, "before");
    assert(first.kind == "Log" && !first.truncated && first.text.ends_with(log.bytes));
    for (auto field : {"Check 3", "local-123", "Failed", "before", "Check changes"})
        assert(first.text.find(field) != string::npos);
    log.clipped = true;
    log.bytes = string("a\0b", 3);
    auto second = validation(origin, log, TaskCheck::Cancelled, "");
    assert(second.truncated && second.text.ends_with("a�b") && second.text.find("Cancelled") != string::npos);
    task_diff::Snapshot snapshot;
    assert(diff(origin, snapshot).text.empty());
    snapshot.head = "head-1";
    snapshot.base = "base-1";
    snapshot.patch = "+new content";
    snapshot.notice = "Skipped binary";
    auto mixed = diff(origin, snapshot);
    assert(mixed.truncated && mixed.text.find(snapshot.notice) != string::npos &&
           mixed.text.ends_with(snapshot.patch));
    snapshot.complete = true;
    snapshot.notice.clear();
    snapshot.fingerprint = "result";
    auto full = diff(origin, snapshot);
    assert(!full.truncated && full.text.ends_with(snapshot.patch));
    assert(full.text.find("head-1") != string::npos && full.text.find("base-1") != string::npos &&
           full.text.find("result") != string::npos);
    snapshot.patch = string(128 * 1024 - 1, 'a') + "文";
    auto long_patch = diff(origin, snapshot);
    assert(long_patch.truncated && long_patch.text.ends_with("aaaa"));
    assert(g_utf8_validate(long_patch.text.data(), long_patch.text.size(), nullptr));
    materials::Packet packet;
    packet.project = "project";
    packet.conversation = "local";
    assert(!append(packet, {}) && append(packet, first));
    for (size_t i = 1; i < materials::max_items; ++i)
        assert(append(packet, mixed));
    auto old = packet;
    assert(!append(packet, long_patch) && old == packet && packet.items.front() == first);
    assert(materials::Packet::decode(packet.encode(), packet.project) == packet);
}

GtkWidget *child(GtkWidget *w, GType type, string_view text) {
    if (!gtk_widget_get_visible(w))
        return nullptr;
    if (g_type_is_a(G_OBJECT_TYPE(w), type)) {
        if (GTK_IS_BUTTON(w) && gtk_button_get_label(GTK_BUTTON(w)) &&
            text == gtk_button_get_label(GTK_BUTTON(w)))
            return w;
        if (GTK_IS_LABEL(w) && string_view(gtk_label_get_text(GTK_LABEL(w))).find(text) != string_view::npos)
            return w;
        if (GTK_IS_TEXT_VIEW(w)) {
            auto *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(w));
            GtkTextIter a, b;
            gtk_text_buffer_get_bounds(buffer, &a, &b);
            g_autofree char *body = gtk_text_buffer_get_text(buffer, &a, &b, true);
            if (string_view(body).find(text) != string_view::npos)
                return w;
        }
    }
    for (auto *sub = gtk_widget_get_first_child(w); sub; sub = gtk_widget_get_next_sibling(sub))
        if (auto *result = child(sub, type, text))
            return result;
    return nullptr;
}

GtkWidget *dialog(GtkWidget *parent, const char *name) {
    auto *list = gtk_window_get_toplevels();
    for (guint i = 0; i < g_list_model_get_n_items(list); ++i) {
        g_autoptr(GtkWindow) w = GTK_WINDOW(g_list_model_get_item(list, i));
        if (gtk_window_get_transient_for(w) == GTK_WINDOW(parent) &&
            !g_strcmp0(gtk_window_get_title(w), name))
            return GTK_WIDGET(w);
    }
    return nullptr;
}

void click(GtkWidget *owner, const char *label) {
    auto *button = child(owner, GTK_TYPE_BUTTON, label);
    if (!button || !gtk_widget_is_sensitive(button))
        g_error("Missing or disabled button: %s", label);
    g_signal_emit_by_name(button, "clicked");
}

void wait(GtkWidget *queue, const char *result) {
    auto deadline = g_get_monotonic_time() + 15 * G_USEC_PER_SEC;
    while (!child(queue, GTK_TYPE_LABEL, result)) {
        assert(g_get_monotonic_time() < deadline);
        g_main_context_iteration(nullptr, false);
        g_usleep(1000);
    }
}

void test_queue(const fs::path &home) {
    auto *parent = gtk_window_new();
    EvaContext scope{"local", "pane", "project", 1};
    unsigned messages = 0;
    auto channel = make_shared<EvaChannel>(scope, [&](JsonObject *body) {
        assert(scope.matches(body));
        assert(!g_strcmp0(json_object_get_string_member(body, "action"), "pause"));
        assert(json_object_get_size(body) == 3);
        ++messages;
        return true;
    });
    TaskDraft task{
        "Review logs", "echo command-only",
        "if test -f done; then echo retry-only; else touch done; echo failed-output >&2; exit 1; fi"};
    assert(queue_task_draft(GTK_WINDOW(parent), home.string(), task, {}, channel));
    auto *q = dialog(parent, "Agent Workspace · Local tasks");
    const char *add = "Add captured validation log to context";
    click(q, "Review");
    click(dialog(q, "Review task"), "Approve for queue");
    click(q, "Start queue");
    wait(q, "Check failed");
    click(q, add);
    auto *context = dialog(q, "Task context");
    assert(child(context, GTK_TYPE_TEXT_VIEW, "failed-output") &&
           child(context, GTK_TYPE_TEXT_VIEW, "Failed"));
    assert(!child(context, GTK_TYPE_TEXT_VIEW, "command-only") && !messages);
    click(context, "Close");
    click(q, "Validate");
    click(dialog(q, "Run verification again?"), "Run verification");
    wait(q, "Check passed");
    click(q, add);
    context = dialog(q, "Task context");
    auto *first = child(context, GTK_TYPE_TEXT_VIEW, "failed-output");
    auto *second = child(context, GTK_TYPE_TEXT_VIEW, "retry-only");
    assert(first && second && first != second && child(first, GTK_TYPE_TEXT_VIEW, "Check 1"));
    assert(child(second, GTK_TYPE_TEXT_VIEW, "Check 2") &&
           !child(second, GTK_TYPE_TEXT_VIEW, "failed-output"));
    assert(!child(context, GTK_TYPE_TEXT_VIEW, "command-only") && !messages);
    click(context, "Copy to Eva materials");
    auto *eva = dialog(context, "Ask Eva");
    assert(eva && messages == 1);
    assert(child(eva, GTK_TYPE_LABEL, "Validation log · Check 1"));
    assert(child(eva, GTK_TYPE_LABEL, "Validation log · Check 2"));
    channel->invalidate();
    assert(!dialog(context, "Ask Eva"));
    click(context, "Copy to Eva materials");
    assert(!dialog(context, "Ask Eva") && messages == 1);
    click(context, "Close");
    click(q, "Context");
    context = dialog(q, "Task context");
    assert(!child(context, GTK_TYPE_BUTTON, "Copy to Eva materials"));
    assert(child(context, GTK_TYPE_TEXT_VIEW, "failed-output"));
    gtk_window_destroy(GTK_WINDOW(parent));
}
} // namespace

int main() {
    excerpts();
    g_autofree char *tmp = g_dir_make_tmp("temper-task-evidence-XXXXXX", nullptr);
    assert(tmp);
    auto home = fs::canonical(tmp);
    for (auto key : {"HOME", "XDG_STATE_HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME"})
        g_setenv(key, home.c_str(), true);
    if (gtk_init_check())
        test_queue(home);
    fs::remove_all(home);
    cout << "PASS captured task diff and log, retry isolation and explicit Eva draft\n";
}
