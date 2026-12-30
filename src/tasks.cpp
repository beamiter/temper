#include "tasks.hpp"
#include "file_access.hpp"
#include "task_review.hpp"
#include "ui.hpp"

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <memory>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace temper {
namespace {
using namespace ui;
using std::string;
using std::to_string;
using Phase = TaskPhase;

struct Job : TaskDraft {
    Phase phase = Phase::Draft;
    TaskCheck validation = TaskCheck::NotRun;
    TaskObserver observer;
    task_review::Workspace workspace;
    string fingerprint;
    bool changed = false;
    GtkWidget *changes{}, *shell{}, *location{}, *mode{};
    GtkWidget *status{}, *review{}, *skip{}, *log{};
    size_t bytes = 0;
    ~Job() {
        // Closing the queue or loading a replacement discards open drafts.
        // A completed job must never report a second outcome.
        if (observer && (phase == Phase::Draft || phase == Phase::Ready || phase == Phase::Running ||
                         phase == Phase::Checking))
            observer(Phase::Stopped, phase == Phase::Checking ? TaskCheck::Cancelled : validation);
    }
    void show_mode() { gtk_label_set_text(GTK_LABEL(mode), isolated ? "Git worktree" : "Current directory"); }
    void describe(const string &message) {
        gtk_label_set_text(GTK_LABEL(status), message.c_str());
        gtk_widget_set_tooltip_text(status, message.c_str());
    }
    void set(Phase value, const string &message) {
        phase = value;
        describe(message);
        gtk_widget_remove_css_class(status, "good");
        gtk_widget_remove_css_class(status, "bad");
        if (value == Phase::Failed)
            gtk_widget_add_css_class(status, "bad");
        else if (value == Phase::Passed && validation != TaskCheck::Inconclusive)
            gtk_widget_add_css_class(status, "good");
        visible(review, value == Phase::Draft);
        visible(skip, value == Phase::Draft || value == Phase::Ready);
        bool finished = value == Phase::Passed || value == Phase::Failed || value == Phase::Stopped;
        visible(changes, finished && !workspace.base.empty());
        if (shell)
            visible(shell, finished && workspace.tree && !workspace.base.empty());
        if (observer)
            observer(phase, validation);
    }
    void append(const string &message) {
        auto *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(log));
        GtkTextIter end;
        gtk_text_buffer_get_end_iter(buffer, &end);
        gtk_text_buffer_insert(buffer, &end, message.c_str(), -1);
        gtk_text_view_scroll_to_iter(GTK_TEXT_VIEW(log), &end, 0, false, 0, 0);
    }
};

struct Queue {
    GtkWindow *window{};
    GtkWidget *list{}, *start{}, *stop{}, *message{};
    GtkWidget *policy{}, *load{}, *save{};
    string cwd;
    OpenTaskShell open_shell;
    // Stop and a subsequent Start must not allow an old worker to launch a command.
    unsigned revision = 0;
    std::vector<std::unique_ptr<Job>> jobs;
    Job *current = nullptr;
    GPid child = 0;
    int fd = -1;
    guint timer = 0;
    bool clipped = false;

    void say(const string &s) { gtk_label_set_text(GTK_LABEL(message), s.c_str()); }
    void idle(const string &s) {
        ++revision;
        current = nullptr;
        gtk_widget_set_sensitive(policy, true);
        gtk_widget_set_sensitive(load, true);
        gtk_widget_set_sensitive(save, !jobs.empty());
        gtk_widget_set_sensitive(start, true);
        gtk_widget_set_sensitive(stop, false);
        say(s);
    }
    void drain() {
        // Keep consuming output after the cap to avoid stalling a child.
        constexpr size_t limit = 128 * 1024;
        char bytes[8192];
        for (int n = 0; n < 16; ++n) {
            auto count = read(fd, bytes, sizeof(bytes));
            if (count <= 0)
                break;
            auto keep = std::min(limit - current->bytes, size_t(count));
            if (keep)
                current->append(take(g_utf8_make_valid(bytes, keep)));
            current->bytes += keep;
            if (keep < size_t(count) && !clipped) {
                clipped = true;
                current->append("\n[Output truncated]\n");
            }
        }
    }
    int reap(bool display) {
        if (!child)
            return -1;
        if (timer)
            g_source_remove(timer);
        timer = 0;
        // Signal the group before reaping the leader. Its PID is still reserved.
        kill(-child, SIGKILL);
        int result = 0;
        pid_t waited;
        do {
            waited = waitpid(child, &result, 0);
        } while (waited < 0 && errno == EINTR);
        if (display)
            drain();
        g_spawn_close_pid(child);
        child = 0;
        close(fd);
        fd = -1;
        return waited > 0 && WIFEXITED(result) ? WEXITSTATUS(result) : -1;
    }
    ~Queue() { reap(false); }

    void cancel() {
        if (!current)
            return;
        reap(true);
        if (current->phase == Phase::Checking)
            current->validation = TaskCheck::Cancelled;
        current->set(Phase::Stopped, "Stopped");
        if (current->workspace.tree)
            current->append("\nStopped. Any worktree created during preparation is retained.\n");
        idle("Queue paused after stop");
    }

    bool active(unsigned version) const {
        // local::background only delivers to a live owner with children. A
        // temporarily unmapped window can still have a running queue.
        return current && revision == version;
    }

    void fail(const string &error) {
        if (current->phase == Phase::Checking)
            current->validation = TaskCheck::Inconclusive;
        current->append("\n" + error + "\n");
        current->set(Phase::Failed, "Launch failed");
        idle("Queue paused · " + error);
    }

    void prepare() {
        auto &job = *current;
        job.set(Phase::Running, job.isolated ? "Preparing worktree…" : "Preparing…");
        job.workspace.cwd = cwd;
        if (auto &plan = job.workspace.tree) {
            string details = plan->branch + "   ·   " + plan->cwd;
            gtk_label_set_text(GTK_LABEL(job.location), details.c_str());
            gtk_widget_set_tooltip_text(job.location, details.c_str());
            visible(job.location, true);
            job.append("\nBranch: " + plan->branch + "\nWorktree: " + plan->path + "\n");
        } else if (job.isolated) {
            return fail("Missing worktree approval. Review the task again.");
        }
        struct Prepared {
            task_review::Workspace workspace;
            string error;
        };
        local::background<Prepared>(
            GTK_WIDGET(window),
            [context = job.workspace]() mutable {
                try {
                    if (context.tree) {
                        auto &tree = *context.tree;
                        task_tree::create(tree);
                        context.root = tree.path;
                        context.base = tree.base;
                        context.cwd = tree.cwd;
                    } else {
                        auto baseline = task_diff::baseline(context.cwd);
                        context.root = baseline.root;
                        context.base = baseline.base;
                    }
                    return Prepared{std::move(context), {}};
                } catch (const std::exception &e) {
                    return Prepared{{}, e.what()};
                }
            },
            [this, version = ++revision](Prepared result) {
                if (!active(version))
                    return;
                if (!result.error.empty())
                    return fail(result.error);
                current->workspace = std::move(result.workspace);
                current->append("\nDirectory: " + current->workspace.cwd + "\n");
                if (!current->workspace.base.empty())
                    current->append("Base commit: " + current->workspace.base + "\n");
                launch(false);
            });
    }

    void launch(bool checking) {
        auto &workspace = current->workspace;
        auto directory = workspace.cwd;
        if (workspace.tree) {
            try {
                if (checking)
                    task_tree::validate(*workspace.tree);
                else
                    task_tree::validate_start(*workspace.tree);
                // The descriptor belongs to this reviewed worktree even if its
                // path is renamed between validation and the child's chdir.
                directory = "/proc/self/fd/" + to_string(task_tree::directory_fd(*workspace.tree));
            } catch (const std::exception &e) {
                return fail(e.what());
            }
        }
        const auto &command = checking ? current->check : current->command;
        current->append((checking ? "\nVerify $ " : "$ ") + command + "\n");
        const char *args[] = {"/bin/sh", "-c", command.c_str(), nullptr};
        GError *error = nullptr;
        auto success = g_spawn_async_with_pipes_and_fds(
            directory.c_str(), args, nullptr, GSpawnFlags(G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_CLOEXEC_PIPES),
            [](gpointer) {
                if (setpgid(0, 0) != 0 || dup2(STDOUT_FILENO, STDERR_FILENO) < 0)
                    _exit(125);
            },
            nullptr, -1, -1, -1, nullptr, nullptr, 0, &child, nullptr, &fd, nullptr, &error);
        if (!success || fcntl(fd, F_SETFL, O_NONBLOCK) < 0) {
            if (success)
                reap(false);
            else
                child = 0;
            string detail = error ? error->message : "Could not open the command output";
            g_clear_error(&error);
            return fail(detail);
        }
        current->bytes = 0;
        clipped = false;
        current->describe(checking ? "Verifying" : "Running");
        timer =
            g_timeout_add(40, [](gpointer p) -> gboolean { return static_cast<Queue *>(p)->poll(); }, this);
    }
    void passed(const string &message) {
        current->set(Phase::Passed, message);
        current = nullptr;
        run();
    }

    // Bind a successful check to both snapshots. A formatting step or an
    // intervening edit must not make a different tree look verified.
    void capture(bool after) {
        current->describe("Comparing changes…");
        local::background<task_diff::Snapshot>(
            GTK_WIDGET(window), [context = current->workspace] { return task_review::inspect(context); },
            [this, version = ++revision, after](task_diff::Snapshot result) {
                if (!active(version))
                    return;
                string fingerprint = result.complete ? result.fingerprint : "";
                if (!result.notice.empty())
                    current->append("\nReview: " + result.notice + "\n");
                if (!after) {
                    current->fingerprint = std::move(fingerprint);
                    return launch(true);
                }
                if (fingerprint.empty() || current->fingerprint.empty()) {
                    current->validation = TaskCheck::Inconclusive;
                    return passed("Check exited 0 · incomplete snapshot");
                }
                if (fingerprint != current->fingerprint) {
                    current->changed = true;
                    current->validation = TaskCheck::Inconclusive;
                    return passed("Check exited 0 · changes differ");
                }
                current->validation = TaskCheck::Passed;
                passed("Verified");
            });
    }

    bool poll() {
        drain();
        siginfo_t info{};
        if (waitid(P_PID, child, &info, WEXITED | WNOHANG | WNOWAIT) != 0 || info.si_pid != child)
            return true;
        timer = 0;
        auto code = reap(true);
        bool verifying = current->phase == Phase::Checking;
        if (verifying)
            current->validation = code == 0  ? TaskCheck::Passed
                                  : code > 0 ? TaskCheck::Failed
                                             : TaskCheck::Inconclusive;
        auto result = code < 0 ? "Terminated" : "Exit " + to_string(code);
        current->append("\n" + result + "\n");
        if (code != 0) {
            current->set(Phase::Failed, (verifying ? "Check failed · " : "Failed · ") + result);
            if (code > 0 && gtk_check_button_get_active(GTK_CHECK_BUTTON(policy))) {
                current = nullptr;
                run();
            } else
                idle("Paused after failure. Start to continue.");
        } else if (!verifying && !current->check.empty()) {
            current->validation = TaskCheck::Running;
            current->set(Phase::Checking, "Preparing check…");
            if (current->workspace.base.empty())
                launch(true);
            else
                capture(false);
        } else if (verifying && !current->workspace.base.empty()) {
            current->validation = TaskCheck::Running;
            capture(true);
        } else {
            passed(verifying ? "Check passed" : "Passed");
        }
        return false;
    }
    void run() {
        if (current)
            return;
        for (auto &item : jobs) {
            if (item->phase == Phase::Draft)
                return idle("Review or skip the next draft");
            if (item->phase != Phase::Ready)
                continue;
            current = item.get();
            gtk_widget_set_sensitive(policy, false);
            gtk_widget_set_sensitive(load, false);
            gtk_widget_set_sensitive(save, false);
            gtk_widget_set_sensitive(start, false);
            gtk_widget_set_sensitive(stop, true);
            say("Running · " + current->name);
            prepare();
            return;
        }
        idle("No pending tasks");
    }

    void review(Job *job) {
        task_review::approve(window, cwd, *job, [job](std::optional<task_tree::Plan> plan) {
            if (job->phase != Phase::Draft)
                return;
            job->isolated = plan.has_value();
            job->workspace.tree = std::move(plan);
            job->show_mode();
            job->set(Phase::Ready, "Approved");
        });
    }

    void terminal(Job *job) {
        if (!open_shell || !job->workspace.tree || job->workspace.base.empty())
            return;
        try {
            task_tree::validate(*job->workspace.tree);
            gtk_window_set_modal(window, false);
            open_shell(job->workspace.cwd, task_tree::directory_fd(*job->workspace.tree));
        } catch (const std::exception &e) {
            say(e.what());
        }
    }

    void draft(TaskDraft task) {
        if (jobs.size() >= 48)
            return say("Task limit reached. Close the window to clear the queue.");
        auto *job = jobs.emplace_back(std::make_unique<Job>()).get();
        static_cast<TaskDraft &>(*job) = std::move(task);
        auto *card = add(list, styled(column(8), "card"));
        auto *bar = add(card, row(6));
        add(bar, expand(label(to_string(jobs.size()) + "   " + job->name)));
        job->mode = add(bar, label("", "caption"));
        add(bar, gtk_separator_new(GTK_ORIENTATION_VERTICAL));
        job->show_mode();
        job->status = add(bar, label("Draft", "caption"));
        job->changes = add(bar, button("Changes", [this, job] {
                               task_review::changes(window, job->name, job->workspace,
                                                    {job->validation, job->fingerprint, job->changed});
                           }));
        visible(job->changes, false);
        if (open_shell) {
            job->shell = add(bar, button("Open terminal", [this, job] { terminal(job); }));
            visible(job->shell, false);
        }
        job->review = add(bar, button("Review", [this, job] { review(job); }));
        job->skip = add(bar, button("Skip", [job] {
                            if (job->phase == Phase::Draft || job->phase == Phase::Ready)
                                job->set(Phase::Skipped, "Skipped");
                        }));
        job->location = add(card, label("", "monospace"));
        gtk_label_set_selectable(GTK_LABEL(job->location), true);
        gtk_label_set_ellipsize(GTK_LABEL(job->location), PANGO_ELLIPSIZE_MIDDLE);
        visible(job->location, false);
        auto *expander = add(card, gtk_expander_new("Commands and output"));
        job->log = gtk_text_view_new();
        gtk_text_view_set_editable(GTK_TEXT_VIEW(job->log), false);
        gtk_text_view_set_monospace(GTK_TEXT_VIEW(job->log), true);
        gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(job->log), GTK_WRAP_WORD_CHAR);
        auto *area = scroll(job->log);
        gtk_widget_set_size_request(area, -1, 150);
        gtk_expander_set_child(GTK_EXPANDER(expander), area);
        job->append(job->command + "\n");
        if (!job->check.empty())
            job->append("Verify: " + job->check + "\n");
        if (!current) {
            gtk_widget_set_sensitive(save, true);
            say("Review each draft, then start the queue");
        }
    }
    void load_saved(const string &name) {
        if (current)
            return;
        auto plan = load_task_plan(cwd, name);
        clear(list);
        jobs.clear();
        gtk_check_button_set_active(GTK_CHECK_BUTTON(policy), false);
        for (auto &item : plan)
            draft(std::move(item));
        idle("Loaded as drafts. Review again before running.");
    }

    void list_dialog(bool saving) {
        if (current || (saving && jobs.empty()))
            return;
        std::vector<string> names;
        try {
            names = task_lists(cwd);
        } catch (const std::exception &e) {
            return say(e.what());
        }
        if (names.empty() && !saving)
            return say("No task lists in this directory");
        auto *body = pad(column(12), 18);
        auto *d = dialog(window, saving ? "Save task list" : "Load task list", 530, -1, body);
        add(body, label(cwd, "monospace"));
        auto *hint = add(
            body, label(saving ? "This saves every task and its worktree option. Commands and checks are "
                                 "stored as plain text. An existing list with the same name will be replaced."
                               : "Loading replaces the entire queue and its results. Tasks return to draft "
                                 "status and must be approved again."));
        gtk_label_set_wrap(GTK_LABEL(hint), true);
        gtk_label_set_ellipsize(GTK_LABEL(hint), PANGO_ELLIPSIZE_NONE);
        GtkWidget *field{};
        if (saving) {
            field = add(body, gtk_entry_new());
            gtk_entry_set_max_length(GTK_ENTRY(field), 64);
            gtk_entry_set_placeholder_text(GTK_ENTRY(field), "List name");
        } else {
            std::vector<const char *> choices;
            for (auto &s : names)
                choices.push_back(s.c_str());
            choices.push_back(nullptr);
            field = add(body, gtk_drop_down_new_from_strings(choices.data()));
        }
        auto *error = add(body, label("", "bad"));
        auto *buttons = add(body, row());
        add(buttons, button("Cancel", [d] { gtk_window_destroy(d); }));
        add(buttons,
            button(saving ? "Save or replace" : "Load as drafts", [this, saving, d, field, error, names] {
                if (current)
                    return;
                try {
                    if (saving) {
                        auto name = string(gtk_editable_get_text(GTK_EDITABLE(field)));
                        if (names.size() >= 256 && std::ranges::find(names, name) == names.end()) {
                            gtk_label_set_text(GTK_LABEL(error), "Limit of 256 lists reached");
                            return;
                        }
                        TaskPlan plan;
                        for (auto &j : jobs)
                            plan.push_back(*j);
                        save_task_plan(cwd, name, plan);
                        say("Saved task definitions only");
                    } else {
                        auto idx = gtk_drop_down_get_selected(GTK_DROP_DOWN(field));
                        if (idx >= names.size())
                            return;
                        load_saved(names[idx]);
                    }
                    gtk_window_destroy(d);
                } catch (const std::exception &e) {
                    gtk_label_set_text(GTK_LABEL(error), e.what());
                }
            }));
        gtk_window_present(d);
    }
};
Queue *open_queue(GtkWindow *parent, string cwd, OpenTaskShell open = {}) {
    auto *box = pad(column(10), 18);
    auto *window = dialog(parent, "Agent Workspace · Local tasks", 720, 620, box);
    auto *q = new Queue;
    g_object_set_data_full(G_OBJECT(window), "temper-tasks", q,
                           [](gpointer v) { delete static_cast<Queue *>(v); });
    q->cwd = std::move(cwd);
    q->window = window;
    q->open_shell = std::move(open);
    auto *head = add(box, row());
    add(head, expand(label("Task queue", "title")));
    add(head, button(
                  "Worktrees", [q] { task_review::retained(q->window, q->cwd, q->open_shell); },
                  "Find task branches and review changes from their starting commit"));
    q->save = add(head, button("Save list", [q] { q->list_dialog(true); }));
    q->load = add(head, button("Load list", [q] { q->list_dialog(false); }));
    add(box, label(q->cwd, "monospace"));
    add(box, label("Closing stops tasks and discards results. Created worktrees and branches are kept.",
                   "caption"));
    auto input = [box](const char *title, int count) {
        auto *entry = add(box, gtk_entry_new());
        gtk_entry_set_placeholder_text(GTK_ENTRY(entry), title);
        gtk_entry_set_max_length(GTK_ENTRY(entry), count);
        return entry;
    };
    auto *name = input("Task name", 120);
    auto *cmd = input("Local shell command", 4096);
    auto *check = input("Verification command after success (optional)", 4096);
    auto *separate = add(box, gtk_check_button_new_with_label("Use a separate Git worktree"));
    gtk_widget_set_tooltip_text(separate, "Run in a new branch from HEAD and keep it for review.");
    q->policy =
        add(box, gtk_check_button_new_with_label("Continue with approved tasks if a command or check fails"));
    auto *bar = add(box, row());
    add(bar, button("Add draft", [q, name, cmd, check, separate] {
            auto get = [](GtkWidget *w) { return string(gtk_editable_get_text(GTK_EDITABLE(w))); };
            auto title = get(name), script = get(cmd), test = get(check);
            if (!valid_draft({title, script, test})) {
                q->say("Enter a task name and one-line commands without controls");
                return;
            }
            auto size = q->jobs.size();
            q->draft({title, script, test, bool(gtk_check_button_get_active(GTK_CHECK_BUTTON(separate)))});
            if (q->jobs.size() > size)
                for (auto *w : {name, cmd, check})
                    gtk_editable_set_text(GTK_EDITABLE(w), "");
        }));
    q->message = add(bar, expand(label("", "muted")));
    q->stop = add(bar, button("Stop", [q] { q->cancel(); }));
    q->start = add(bar, styled(button("Start queue", [q] { q->run(); }), "suggested-action"));
    q->list = column(8);
    add(box, scroll(q->list));
    q->idle("Add a draft to begin");
    gtk_window_present(window);
    return q;
}
} // namespace

void tasks(GtkWindow *parent, string cwd, OpenTaskShell open) {
    open_queue(parent, std::move(cwd), std::move(open));
}

bool queue_task_draft(GtkWindow *parent, string cwd, TaskDraft draft, TaskObserver observer) {
    if (!valid_draft(draft) || !cwd.starts_with('/') || !g_file_test(cwd.c_str(), G_FILE_TEST_IS_DIR))
        return false;
    auto *queue = open_queue(parent, std::move(cwd));
    queue->draft(std::move(draft));
    if (queue->jobs.empty())
        return false;
    queue->jobs.front()->observer = std::move(observer);
    return true;
}
} // namespace temper
