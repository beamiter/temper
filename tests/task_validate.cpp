#include "tasks.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <git2.h>
#include <memory>
#include <string_view>

namespace {
using namespace std;
using namespace temper;
namespace fs = std::filesystem;

GtkWidget *dialog(GtkWidget *parent, const char *title) {
    auto *list = gtk_window_get_toplevels();
    for (guint i = 0; i < g_list_model_get_n_items(list); ++i) {
        g_autoptr(GtkWindow) w = GTK_WINDOW(g_list_model_get_item(list, i));
        if (gtk_window_get_transient_for(w) == GTK_WINDOW(parent) &&
            !g_strcmp0(gtk_window_get_title(w), title))
            return GTK_WIDGET(w);
    }
    g_error("Missing task dialog: %s", title);
}

// Ignore hidden cards as well as buttons that are hidden individually.
GtkWidget *find(GtkWidget *node, GType type, string_view text) {
    if (!gtk_widget_get_visible(node))
        return nullptr;
    if (g_type_is_a(G_OBJECT_TYPE(node), type)) {
        if (text.empty())
            return node;
        if (GTK_IS_LABEL(node) &&
            string_view(gtk_label_get_text(GTK_LABEL(node))).find(text) != string_view::npos)
            return node;
        auto *name = GTK_IS_BUTTON(node)         ? gtk_button_get_label(GTK_BUTTON(node))
                     : GTK_IS_ENTRY(node)        ? gtk_entry_get_placeholder_text(GTK_ENTRY(node))
                     : GTK_IS_CHECK_BUTTON(node) ? gtk_check_button_get_label(GTK_CHECK_BUTTON(node))
                                                 : nullptr;
        if (name && name == text)
            return node;
    }
    for (auto *child = gtk_widget_get_first_child(node); child; child = gtk_widget_get_next_sibling(child))
        if (auto *found = find(child, type, text))
            return found;
    return nullptr;
}

bool enabled(GtkWidget *w, const char *name) {
    auto *button = find(w, GTK_TYPE_BUTTON, name);
    return button && gtk_widget_is_sensitive(button);
}

void click(GtkWidget *w, const char *name) {
    if (!enabled(w, name))
        g_error("Missing or disabled button: %s", name);
    g_signal_emit_by_name(find(w, GTK_TYPE_BUTTON, name), "clicked");
}

void until(auto ready, const char *step) {
    auto limit = g_get_monotonic_time() + 12 * G_USEC_PER_SEC;
    while (!ready()) {
        if (g_get_monotonic_time() >= limit)
            g_error("Timed out waiting for %s", step);
        g_main_context_iteration(nullptr, false);
        g_usleep(1000);
    }
}

void exercise(const fs::path &home) {
    const auto cwd = home / "local project";
    fs::create_directory(cwd); // No Git baseline or worktree.
    auto *parent = gtk_window_new();
    auto trace = [&] {
        ifstream input(home / "trace");
        string text;
        getline(input, text);
        return text;
    };
    auto queue_for = [&](TaskDraft draft, TaskObserver observer = {}) {
        assert(queue_task_draft(GTK_WINDOW(parent), cwd.string(), std::move(draft), std::move(observer)));
        return dialog(parent, "Agent Workspace · Local tasks");
    };
    GtkWidget *q = nullptr;
    auto approve = [&] {
        assert(!enabled(q, "Hide") && !enabled(q, "Validate"));
        click(q, "Review");
        click(dialog(q, "Review task"), "Approve for queue");
        assert(!enabled(q, "Hide") && !enabled(q, "Validate"));
    };
    auto idle = [&] { until([&] { return enabled(q, "Start queue"); }, "idle task queue"); };
    const string verify =
        R"(printf c >> "$HOME/trace"; if test -e "$HOME/wait"; then exec sleep 30; fi; test -e "$HOME/pass" || exit 7)";
    auto recheck = [&](int number) {
        click(q, "Validate");
        auto *confirm = dialog(q, "Run verification again?");
        auto *view = GTK_TEXT_VIEW(find(confirm, GTK_TYPE_TEXT_VIEW, {}));
        assert(view && !gtk_text_view_get_editable(view));
        auto *buffer = gtk_text_view_get_buffer(view);
        GtkTextIter begin, end;
        gtk_text_buffer_get_bounds(buffer, &begin, &end);
        g_autofree char *details = gtk_text_buffer_get_text(buffer, &begin, &end, false);
        assert(details == "Directory\n" + cwd.string() + "\n\nCheck " + to_string(number) + "\n" + verify);
        return confirm;
    };
    auto result = [&](int n, string_view status) {
        auto *number = find(q, GTK_TYPE_LABEL, "Check " + to_string(n) + " ·");
        assert(number);
        auto *outcome = gtk_widget_get_next_sibling(number);
        assert(GTK_IS_LABEL(outcome) && gtk_label_get_text(GTK_LABEL(outcome)) == status);
    };
    auto attempt = [&](int n, string_view status) {
        idle();
        assert(enabled(q, "Validate") && enabled(q, "Hide"));
        result(n, status);
        assert(trace() == "m" + string(n, 'c'));
        assert(find(q, GTK_TYPE_LABEL, "Approved")); // Second task still waiting.
    };

    using Event = pair<TaskPhase, TaskCheck>;
    auto events = make_shared<vector<Event>>();
    q = queue_for({"Main task", R"(printf m >> "$HOME/trace")", verify},
                  [events](auto phase, auto check) { events->emplace_back(phase, check); });
    approve();
    gtk_editable_set_text(GTK_EDITABLE(find(q, GTK_TYPE_ENTRY, "Task name")), "Later task");
    gtk_editable_set_text(GTK_EDITABLE(find(q, GTK_TYPE_ENTRY, "Local shell command")),
                          R"(printf x >> "$HOME/trace")");
    click(q, "Add draft");
    approve();
    click(q, "Start queue");
    attempt(1, "Check failed · Exit 7");
    assert(!events->empty() && events->back() == Event(TaskPhase::Failed, TaskCheck::Failed));
    auto initial = *events;

    click(q, "Hide");
    assert(!find(q, GTK_TYPE_LABEL, "Main task") && find(q, GTK_TYPE_LABEL, "Later task"));
    assert(!enabled(q, "Validate") && !enabled(q, "Restore"));
    click(q, "Hidden tasks (1)");
    assert(find(q, GTK_TYPE_LABEL, "Main task") && !find(q, GTK_TYPE_LABEL, "Later task"));
    assert(!enabled(q, "Validate") && !enabled(q, "Hide") && !enabled(q, "Start queue"));
    result(1, "Check failed · Exit 7");
    click(q, "Restore");
    attempt(1, "Check failed · Exit 7");

    click(recheck(2), "Cancel");
    attempt(1, "Check failed · Exit 7");
    // Even when the queue would normally continue on failure, run only this check.
    auto *policy = find(q, GTK_TYPE_CHECK_BUTTON, "Continue with approved tasks if a command or check fails");
    assert(policy);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(policy), true);
    click(recheck(2), "Run verification");
    attempt(2, "Check failed · Exit 7");
    ofstream(home / "pass") << "pass";
    click(recheck(3), "Run verification");
    attempt(3, "Check passed");
    ofstream(home / "wait") << "wait";
    click(recheck(4), "Run verification");
    until([&] { return trace() == "mcccc"; }, "long-running verification");
    result(4, "Verifying");
    assert(!enabled(q, "Validate") && !enabled(q, "Hide"));
    click(q, "Stop");
    attempt(4, "Stopped");
    click(q, "Hide");
    click(q, "Hidden tasks (1)");
    click(q, "Restore");
    attempt(4, "Stopped");
    fs::remove(home / "wait");
    click(recheck(5), "Run verification");
    attempt(5, "Check passed");

    // Replace the approved directory while confirmation is still open.
    auto *confirmation = recheck(6);
    fs::rename(cwd, home / "moved");
    fs::create_directory(cwd);
    click(confirmation, "Run verification");
    idle();
    result(6, "Launch failed");
    assert(find(q, GTK_TYPE_LABEL, "The task directory has changed. Verification was not started."));
    assert(trace() == "mccccc");
    gtk_window_destroy(GTK_WINDOW(q));
    assert(*events == initial);

    // A replacement before approval keeps the draft unapproved. A replacement
    // after approval must never become the working directory of a command.
    q = queue_for({"Pinned directory", R"(printf x >> "$HOME/trace")", ""});
    click(q, "Review");
    fs::rename(cwd, home / "original");
    fs::create_directory_symlink(home / "moved", cwd);
    click(dialog(q, "Review task"), "Approve for queue");
    assert(find(q, GTK_TYPE_LABEL, "Directory changed. Review the task again."));
    assert(enabled(q, "Review"));
    fs::remove(cwd);
    fs::rename(home / "original", cwd);
    approve();
    fs::rename(cwd, home / "approved");
    fs::create_directory(cwd);
    click(q, "Start queue");
    idle();
    assert(find(q, GTK_TYPE_LABEL, "Launch failed"));
    assert(trace() == "mccccc");
    gtk_window_destroy(GTK_WINDOW(q));

    for (auto command : {"exit 9", R"(printf s > "$HOME/started"; exec sleep 30)"}) {
        q = queue_for({"Unsuccessful", command, R"(printf z >> "$HOME/trace")"});
        approve();
        click(q, "Start queue");
        bool stop = string_view(command).starts_with("printf");
        if (stop) {
            until([&] { return fs::exists(home / "started"); }, "running primary command");
            click(q, "Stop");
        }
        idle();
        assert(find(q, GTK_TYPE_LABEL, stop ? "Stopped" : "Failed · Exit 9"));
        assert(!enabled(q, "Validate") && enabled(q, "Hide"));
        gtk_window_destroy(GTK_WINDOW(q));
    }
    assert(trace() == "mccccc");
    // A Git repository without a first commit is not an ordinary directory.
    assert(git_libgit2_init() >= 1);
    git_repository *repo = nullptr;
    assert(!git_repository_init(&repo, cwd.c_str(), false));
    git_repository_free(repo);
    git_libgit2_shutdown();
    events->clear();
    q = queue_for({"No HEAD", "echo before > result", "echo after > result"},
                  [events](auto phase, auto check) { events->emplace_back(phase, check); });
    approve();
    click(q, "Start queue");
    idle();
    result(1, "Check exited 0 · missing Git baseline");
    assert(!events->empty() && events->back() == Event(TaskPhase::Passed, TaskCheck::Inconclusive));
    string final;
    ifstream(cwd / "result") >> final;
    assert(final == "after");
    gtk_window_destroy(GTK_WINDOW(q));
    gtk_window_destroy(GTK_WINDOW(parent));
}
} // namespace

int main() {
    g_autofree char *tmp = g_dir_make_tmp("temper-validation-XXXXXX", nullptr);
    assert(tmp);
    auto home = fs::canonical(tmp);
    for (auto key : {"HOME", "XDG_STATE_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_DATA_HOME"})
        g_setenv(key, home.c_str(), true);
    if (gtk_init_check())
        exercise(home);
    fs::remove_all(home);
}
