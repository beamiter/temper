#include "task_history.hpp"
#include "tasks.hpp"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <string_view>

namespace {
using namespace std;
namespace fs = std::filesystem;

string git(const fs::path &cwd, initializer_list<const char *> args) {
    vector<const char *> argv{"git"};
    argv.insert(argv.end(), args);
    argv.push_back(nullptr);
    g_autoptr(GSubprocessLauncher) launcher = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE);
    g_subprocess_launcher_set_cwd(launcher, cwd.c_str());
    g_autoptr(GSubprocess) child = g_subprocess_launcher_spawnv(launcher, argv.data(), nullptr);
    g_autofree char *out = nullptr;
    assert(child && g_subprocess_communicate_utf8(child, nullptr, nullptr, &out, nullptr, nullptr));
    assert(g_subprocess_get_successful(child));
    return g_strchomp(out);
}

string first_line(const fs::path &path) {
    ifstream input(path);
    string line;
    assert(getline(input, line));
    return line;
}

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

GtkWidget *find(GtkWidget *w, GType type, string_view text = {}) {
    if (g_type_is_a(G_OBJECT_TYPE(w), type)) {
        if (text.empty())
            return w;
        if (GTK_IS_LABEL(w) && string_view(gtk_label_get_text(GTK_LABEL(w))).find(text) != string_view::npos)
            return w;
        auto *name = GTK_IS_BUTTON(w)         ? gtk_button_get_label(GTK_BUTTON(w))
                     : GTK_IS_ENTRY(w)        ? gtk_entry_get_placeholder_text(GTK_ENTRY(w))
                     : GTK_IS_CHECK_BUTTON(w) ? gtk_check_button_get_label(GTK_CHECK_BUTTON(w))
                                              : nullptr;
        if (name && name == text)
            return w;
    }
    for (auto *child = gtk_widget_get_first_child(w); child; child = gtk_widget_get_next_sibling(child))
        if (auto *match = find(child, type, text))
            return match;
    return nullptr;
}

void fill(GtkWidget *w, const char *placeholder, const string &text) {
    auto *entry = find(w, GTK_TYPE_ENTRY, placeholder);
    assert(entry);
    gtk_editable_set_text(GTK_EDITABLE(entry), text.c_str());
}

void click(GtkWidget *w, const char *name) {
    auto *button = find(w, GTK_TYPE_BUTTON, name);
    assert(button && gtk_widget_get_visible(button) && gtk_widget_is_sensitive(button));
    g_signal_emit_by_name(button, "clicked");
}

string preview(GtkWidget *w) {
    auto *view = find(w, GTK_TYPE_TEXT_VIEW);
    assert(view && !gtk_text_view_get_editable(GTK_TEXT_VIEW(view)));
    auto *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    g_autofree char *text = gtk_text_buffer_get_text(buffer, &start, &end, false);
    return text;
}

void exercise(const fs::path &home) {
    auto repo = home / "source project";
    auto cwd = repo / "module";
    fs::create_directories(cwd);
    git(repo, {"init", "-q", "-b", "main"});
    git(repo, {"config", "user.name", "Fixture"});
    git(repo, {"config", "user.email", "fixture@example.invalid"});
    ofstream(cwd / "tracked.txt") << "base\n";
    git(repo, {"add", "--", "module/tracked.txt"});
    git(repo, {"commit", "-qm", "base"});
    auto base = git(repo, {"rev-parse", "HEAD"});
    auto initial = git(repo, {"worktree", "list", "--porcelain"});
    // The original index, working copy and untracked data must all stay separate.
    ofstream(cwd / "tracked.txt") << "staged\n";
    git(repo, {"add", "--", "module/tracked.txt"});
    ofstream(cwd / "tracked.txt") << "local\n";
    ofstream(cwd / "private.txt") << "original only\n";
    const string command = "test \"$(cat tracked.txt)\" = base && test ! -e private.txt && "
                           "echo committed > tracked.txt && git add -- tracked.txt && git commit -qm task && "
                           "echo workspace > extra.txt";
    const string verify =
        "test \"$(cat tracked.txt)\" = committed && test \"$(cat extra.txt)\" = workspace && "
        "pwd -P > \"$HOME/check-location\"";
    auto *parent = gtk_window_new();
    string opened;
    auto new_queue = [&] {
        temper::tasks(GTK_WINDOW(parent), cwd.string(), [&](const string &path, int fd) {
            assert(fd >= 0 && fs::equivalent(path, "/proc/self/fd/" + to_string(fd)));
            opened = path;
        });
        return dialog(parent, "Agent Workspace · Local tasks");
    };
    auto *queue = new_queue();
    auto until = [&](auto ready, const char *step) {
        auto deadline = g_get_monotonic_time() + 12 * G_USEC_PER_SEC;
        while (!ready()) {
            if (g_get_monotonic_time() >= deadline)
                g_error("Timed out waiting for %s", step);
            g_main_context_iteration(nullptr, false);
            g_usleep(1000);
        }
    };
    fill(queue, "Task name", "Isolated edit");
    fill(queue, "Local shell command", command);
    fill(queue, "Verification command after success (optional)", verify);
    auto *isolate = GTK_CHECK_BUTTON(find(queue, GTK_TYPE_CHECK_BUTTON, "Use a separate Git worktree"));
    assert(isolate && !gtk_check_button_get_active(isolate));
    gtk_check_button_set_active(isolate, true);
    click(queue, "Add draft");
    click(queue, "Review");
    auto *review = dialog(queue, "Review task");
    until(
        [&] {
            auto *approve = find(review, GTK_TYPE_BUTTON, "Approve for queue");
            return approve && gtk_widget_is_sensitive(approve);
        },
        "worktree plan");
    auto plan = preview(review);
    for (auto *label : {"Base commit", "Branch", "Worktree", "Directory"})
        assert(plan.find(label) != string::npos);
    assert(plan.find(base) != string::npos && plan.find(command) != string::npos &&
           plan.find(verify) != string::npos);
    auto path_start = plan.find("Worktree\n");
    assert(path_start != string::npos);
    path_start += string_view("Worktree\n").size();
    fs::path proposed = plan.substr(path_start, plan.find('\n', path_start) - path_start);
    assert(proposed.parent_path() == home / "state/temper/worktrees");
    click(review, "Approve for queue");
    assert(find(queue, GTK_TYPE_LABEL, "Approved"));
    assert(!fs::exists(proposed) && !fs::exists(home / "check-location"));
    assert(git(repo, {"worktree", "list", "--porcelain"}) == initial);
    assert(git(repo, {"branch", "--format=%(refname:short)"}) == "main");
    click(queue, "Start queue");
    until([&] { return find(queue, GTK_TYPE_LABEL, "Verified"); }, "verification");
    fs::path location = first_line(home / "check-location");
    auto tree = location.parent_path();
    assert(location == tree / "module" && tree == proposed && fs::is_regular_file(tree / ".git"));
    auto branch = git(tree, {"symbolic-ref", "--short", "HEAD"});
    assert(branch.starts_with("temper/task-") && plan.find(branch) != string::npos);
    assert(git(tree, {"rev-parse", "HEAD^"}) == base);
    assert(git(tree, {"show", "HEAD:module/tracked.txt"}) == "committed");
    assert(git(tree, {"status", "--porcelain"}) == "?? module/extra.txt");
    assert(opened.empty());
    click(queue, "Open terminal");
    assert(opened == location.string());
    click(queue, "Changes");
    auto *changes = dialog(queue, "Task changes");
    until([&] { return find(changes, GTK_TYPE_LABEL, "Verification matches"); }, "change review");
    auto patch = preview(changes);
    assert(patch.find("tracked.txt") != string::npos && patch.find("+committed") != string::npos);
    assert(patch.find("extra.txt") != string::npos && patch.find("+workspace") != string::npos);
    ofstream(location / "extra.txt") << "different\n";
    click(changes, "Refresh");
    until([&] { return find(changes, GTK_TYPE_LABEL, "Changed since verification"); }, "refreshed review");
    assert(preview(changes).find("+different") != string::npos);
    assert(!gtk_widget_is_sensitive(find(changes, GTK_TYPE_BUTTON, "Complete")));
    gtk_window_destroy(GTK_WINDOW(changes));

    // Only the check should run again. Running the original command would
    // fail its clean-worktree precondition and try to commit a second time.
    ofstream(location / "extra.txt") << "workspace\n";
    fs::remove(home / "check-location");
    auto committed = git(tree, {"rev-parse", "HEAD"});
    click(queue, "Validate");
    click(dialog(queue, "Run verification again?"), "Run verification");
    until([&] { return find(queue, GTK_TYPE_LABEL, "Verified"); }, "reverification");
    assert(first_line(home / "check-location") == location && git(tree, {"rev-parse", "HEAD"}) == committed);
    auto record = [&](const char *button, const char *status) {
        click(queue, "Changes");
        auto *popup = dialog(queue, "Task changes");
        auto *mark = find(popup, GTK_TYPE_CHECK_BUTTON, "I reviewed the entire snapshot");
        assert(mark);
        auto *text = find(popup, GTK_TYPE_TEXT_VIEW);
        auto *scroll = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(text));
        until(
            [&] {
                gtk_adjustment_set_value(scroll, gtk_adjustment_get_upper(scroll));
                return gtk_widget_is_sensitive(mark);
            },
            "read last line");
        gtk_check_button_set_active(GTK_CHECK_BUTTON(mark), true);
        click(popup, button);
        until([&] { return find(queue, GTK_TYPE_LABEL, status); }, "review recorded");
        auto *validate = find(queue, GTK_TYPE_BUTTON, "Validate");
        assert(validate && !gtk_widget_get_visible(validate));
    };
    auto saved_records = [&] { return temper::task_history::list(cwd.string()); };
    auto save_record = [&] {
        click(queue, "Save result…");
        click(dialog(queue, "Save task result"), "Save result");
        until([&] { return find(queue, GTK_TYPE_LABEL, "Saved in History"); }, "save record");
        auto entries = saved_records();
        assert(entries.size() == 1);
        return entries.front();
    };
    assert(saved_records().empty());
    click(queue, "Save result…");
    click(dialog(queue, "Save task result"), "Cancel");
    assert(saved_records().empty());
    auto verified = save_record();
    assert(verified.isolated && verified.phase == temper::TaskPhase::Passed &&
           verified.check == temper::TaskCheck::Passed && verified.attempts == 2);
    assert(verified.root == repo && verified.base == base && verified.branch == branch &&
           verified.path == tree);
    assert(verified.accepted.empty() && verified.fingerprint.size() == 64);
    record("Complete", "Completed");
    assert(saved_records().front() == verified);
    auto completed = save_record();
    assert(completed.id == verified.id && completed.saved > verified.saved);
    assert(completed.accepted == verified.fingerprint);
    assert(temper::task_history::list(repo.string()).empty());
    click(queue, "Hide");
    click(queue, "Hidden tasks (1)");
    click(queue, "Restore");
    click(queue, "Changes");
    changes = dialog(queue, "Task changes");
    until([&] { return find(changes, GTK_TYPE_LABEL, "Matches recorded review"); }, "recorded task");
    assert(!find(changes, GTK_TYPE_BUTTON, "Complete"));
    ofstream(location / "extra.txt") << "different\n";
    click(changes, "Refresh");
    until([&] { return find(changes, GTK_TYPE_LABEL, "Changed since recorded review"); }, "recorded drift");
    gtk_window_destroy(GTK_WINDOW(changes));

    click(queue, "Save list");
    auto *save = dialog(queue, "Save task list");
    fill(save, "List name", "Test");
    click(save, "Save or replace");
    const temper::TaskPlan drafts{{"Isolated edit", command, verify, true}};
    assert(temper::load_task_plan(cwd.string(), "Test") == drafts);
    click(queue, "Load list");
    click(dialog(queue, "Load task list"), "Load as drafts");
    assert(find(queue, GTK_TYPE_LABEL, "Draft") && !find(queue, GTK_TYPE_LABEL, "Verified"));
    gtk_window_destroy(GTK_WINDOW(queue));

    // A new queue can reopen the repository's retained worktree. It must not
    // carry the old job's approval, verification or execution subdirectory.
    opened.clear();
    queue = new_queue();
    assert(saved_records().front() == completed);
    click(queue, "History");
    auto *history = dialog(queue, "Task history");
    until([&] { return find(history, GTK_TYPE_LABEL, "Isolated edit"); }, "saved history");
    for (auto *forbidden : {"Start queue", "Validate", "Context", "Review", "Approve for queue"})
        assert(!find(history, GTK_TYPE_BUTTON, forbidden));
    click(history, "Changes");
    until(
        [&] {
            auto *windows = gtk_window_get_toplevels();
            for (guint i = 0; i < g_list_model_get_n_items(windows); ++i) {
                g_autoptr(GtkWindow) w = GTK_WINDOW(g_list_model_get_item(windows, i));
                if (gtk_window_get_transient_for(w) == GTK_WINDOW(history) &&
                    !g_strcmp0(gtk_window_get_title(w), "Task changes"))
                    return true;
            }
            return false;
        },
        "open saved changes");
    changes = dialog(history, "Task changes");
    until([&] { return find(changes, GTK_TYPE_LABEL, "Changed since recorded review"); }, "drift since save");
    assert(!find(changes, GTK_TYPE_BUTTON, "Complete") &&
           !find(changes, GTK_TYPE_BUTTON, "Accept reviewed work"));
    assert(preview(changes).find("+different") != string::npos);
    gtk_window_destroy(GTK_WINDOW(changes));
    click(history, "Delete");
    click(dialog(history, "Delete task result"), "Cancel");
    assert(saved_records().front() == completed);
    click(history, "Delete");
    click(dialog(history, "Delete task result"), "Delete result");
    until([&] { return find(history, GTK_TYPE_LABEL, "No saved results"); }, "delete history");
    assert(saved_records().empty());
    gtk_window_destroy(GTK_WINDOW(history));
    assert(git(tree, {"rev-parse", "HEAD"}) == committed);
    click(queue, "Worktrees");
    auto *retained = dialog(queue, "Task worktrees");
    until([&] { return find(retained, GTK_TYPE_LABEL, branch); }, "retained task branch");
    click(retained, "Changes");
    changes = dialog(retained, "Task changes");
    until([&] { return find(changes, GTK_TYPE_LABEL, "No verification result"); }, "retained changes");
    patch = preview(changes);
    assert(patch.find(base) != string::npos && patch.find("+committed") != string::npos &&
           patch.find("+different") != string::npos);
    gtk_window_destroy(GTK_WINDOW(changes));
    assert(opened.empty());
    click(retained, "Open terminal");
    assert(opened == tree.string() && !gtk_window_get_modal(GTK_WINDOW(queue)));
    gtk_window_destroy(GTK_WINDOW(queue));
    assert(git(tree, {"symbolic-ref", "--short", "HEAD"}) == branch);
    assert(first_line(location / "extra.txt") == "different");
    assert(git(repo, {"rev-parse", "HEAD"}) == base && git(repo, {"branch", "--show-current"}) == "main");
    assert(git(repo, {"show", ":module/tracked.txt"}) == "staged");
    assert(first_line(cwd / "tracked.txt") == "local" && first_line(cwd / "private.txt") == "original only");
    assert(!fs::exists(cwd / "extra.txt"));

    // A successful local check that edits its own input cannot certify the result.
    auto phase = temper::TaskPhase::Draft;
    auto check = temper::TaskCheck::NotRun;
    assert(temper::queue_task_draft(GTK_WINDOW(parent), cwd.string(),
                                    {"Local edit", "echo initial > generated", "echo altered > generated"},
                                    [&](auto state, auto outcome) {
                                        phase = state;
                                        check = outcome;
                                    }));
    queue = dialog(parent, "Agent Workspace · Local tasks");
    click(queue, "Review");
    click(dialog(queue, "Review task"), "Approve for queue");
    click(queue, "Start queue");
    until([&] { return phase == temper::TaskPhase::Passed; }, "local check");
    assert(check == temper::TaskCheck::Inconclusive && first_line(cwd / "generated") == "altered");
    click(queue, "Changes");
    changes = dialog(queue, "Task changes");
    until([&] { return find(changes, GTK_TYPE_LABEL, "Files changed during verification"); }, "local review");
    assert(!find(changes, GTK_TYPE_BUTTON, "Complete") &&
           !find(changes, GTK_TYPE_BUTTON, "Accept reviewed work"));
    gtk_window_destroy(GTK_WINDOW(changes));
    gtk_window_destroy(GTK_WINDOW(queue));

    auto approve = [&](temper::TaskDraft draft) {
        assert(temper::queue_task_draft(GTK_WINDOW(parent), cwd.string(), std::move(draft),
                                        [&](auto state, auto outcome) {
                                            phase = state;
                                            check = outcome;
                                        }));
        queue = dialog(parent, "Agent Workspace · Local tasks");
        click(queue, "Review");
        auto *pending = dialog(queue, "Review task");
        until(
            [&] {
                auto *button = find(pending, GTK_TYPE_BUTTON, "Approve for queue");
                return button && gtk_widget_is_sensitive(button);
            },
            "approval");
        click(pending, "Approve for queue");
        assert(phase == temper::TaskPhase::Ready);
    };

    // Tasks without a verification command can only be accepted by review.
    approve({"Manual", "printf inspected > generated", ""});
    click(queue, "Start queue");
    until([&] { return phase == temper::TaskPhase::Passed; }, "manual review");
    record("Accept reviewed work", "Accepted after review");
    assert(check == temper::TaskCheck::NotRun && first_line(cwd / "generated") == "inspected");
    gtk_window_destroy(GTK_WINDOW(queue));

    // Moving HEAD after review must neither allocate a tree nor fall back to
    // running in the original checkout.
    auto branches = git(repo, {"branch", "--format=%(refname:short)"});
    approve({"Stale", "touch \"$HOME/stale\"", "", true});
    git(repo, {"commit", "--allow-empty", "-qm", "moved"});
    auto worktrees = git(repo, {"worktree", "list", "--porcelain"});
    click(queue, "Start queue");
    until([&] { return phase == temper::TaskPhase::Failed; }, "changed base");
    assert(!fs::exists(home / "stale") && check == temper::TaskCheck::NotRun);
    assert(git(repo, {"branch", "--format=%(refname:short)"}) == branches);
    assert(git(repo, {"worktree", "list", "--porcelain"}) == worktrees);
    gtk_window_destroy(GTK_WINDOW(queue));

    // Stop synchronously while the background baseline reader is pending,
    // then replace the list while its completion callback is outstanding.
    approve({"Stopped", "touch \"$HOME/stopped\"", ""});
    click(queue, "Start queue");
    assert(phase == temper::TaskPhase::Running);
    click(queue, "Stop");
    assert(phase == temper::TaskPhase::Stopped);
    fill(queue, "Task name", "Next");
    fill(queue, "Local shell command", "touch \"$HOME/next\"");
    click(queue, "Add draft");
    click(queue, "Load list");
    click(dialog(queue, "Load task list"), "Load as drafts");
    assert(find(queue, GTK_TYPE_LABEL, "Draft"));
    auto settle = g_get_monotonic_time() + 150000;
    until([&] { return g_get_monotonic_time() >= settle; }, "cancelled worker");
    assert(!fs::exists(home / "stopped") && !fs::exists(home / "next"));
    gtk_window_destroy(GTK_WINDOW(parent));
}
} // namespace

int main() {
    g_autofree char *raw = g_dir_make_tmp("temper-queue-XXXXXX", nullptr);
    assert(raw);
    auto home = fs::canonical(raw);
    g_auto(GStrv) variables = g_listenv();
    for (auto **p = variables; *p; ++p)
        if (g_str_has_prefix(*p, "GIT_"))
            g_unsetenv(*p);
    g_setenv("HOME", home.c_str(), true);
    g_setenv("XDG_CONFIG_HOME", (home / "config").c_str(), true);
    g_setenv("XDG_STATE_HOME", (home / "state").c_str(), true);
    g_setenv("XDG_CACHE_HOME", (home / "cache").c_str(), true);
    g_setenv("GIT_CONFIG_NOSYSTEM", "1", true);
    g_setenv("GIT_CONFIG_GLOBAL", "/dev/null", true);
    g_setenv("GIT_TERMINAL_PROMPT", "0", true);
    if (gtk_init_check())
        exercise(home);
    fs::remove_all(home);
}
