#include "tasks.hpp"
#include "task_plan.hpp"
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
    GtkWidget *status{}, *review{}, *skip{}, *log{};
    size_t bytes = 0;
    ~Job() {
        // Closing the queue or loading a replacement discards open drafts.
        // A completed job must never report a second outcome.
        if (observer && (phase == Phase::Draft || phase == Phase::Ready || phase == Phase::Running ||
                         phase == Phase::Checking))
            observer(Phase::Stopped, phase == Phase::Checking ? TaskCheck::Cancelled : validation);
    }
    void set(Phase value, const string &message) {
        phase = value;
        gtk_label_set_text(GTK_LABEL(status), message.c_str());
        visible(review, value == Phase::Draft);
        visible(skip, value == Phase::Draft || value == Phase::Ready);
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
    std::vector<std::unique_ptr<Job>> jobs;
    Job *current = nullptr;
    GPid child = 0;
    int fd = -1;
    guint timer = 0;
    bool clipped = false;

    void say(const string &s) { gtk_label_set_text(GTK_LABEL(message), s.c_str()); }
    void idle(const string &s) {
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
        idle("Queue paused after stop");
    }

    void launch(bool checking) {
        const auto &command = checking ? current->check : current->command;
        current->append((checking ? "\nVerify $ " : "$ ") + command + "\n");
        const char *args[] = {"/bin/sh", "-c", command.c_str(), nullptr};
        GError *error = nullptr;
        auto success = g_spawn_async_with_pipes_and_fds(
            cwd.c_str(), args, nullptr, GSpawnFlags(G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_CLOEXEC_PIPES),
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
            if (checking)
                current->validation = TaskCheck::Inconclusive;
            current->set(Phase::Failed, "Launch failed");
            if (error)
                current->append(error->message);
            g_clear_error(&error);
            return idle("Queue paused after launch failure");
        }
        current->bytes = 0;
        clipped = false;
        if (checking)
            current->validation = TaskCheck::Running;
        current->set(checking ? Phase::Checking : Phase::Running, checking ? "Verifying" : "Running");
        timer =
            g_timeout_add(40, [](gpointer p) -> gboolean { return static_cast<Queue *>(p)->poll(); }, this);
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
            launch(true);
        } else {
            current->set(Phase::Passed, verifying ? "Verified" : "Passed");
            current = nullptr;
            run();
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
            launch(false);
            return;
        }
        idle("No pending tasks");
    }

    void review(Job *job) {
        auto *body = pad(column(12), 18);
        auto *d = dialog(window, "Review task", 580, 360, body);
        auto *preview = gtk_text_view_new();
        gtk_text_view_set_monospace(GTK_TEXT_VIEW(preview), true);
        gtk_text_view_set_editable(GTK_TEXT_VIEW(preview), false);
        gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(preview), GTK_WRAP_WORD_CHAR);
        string text = "Task\n" + job->name + "\n\nDirectory\n" + cwd + "\n\nCommand\n" + job->command;
        if (!job->check.empty())
            text += "\n\nVerify on success\n" + job->check;
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(preview)), text.c_str(), -1);
        add(body, scroll(preview));
        add(body, label("Runs locally with /bin/sh. An active queue continues in order.", "caption"));
        auto *bar = add(body, row());
        add(bar, button("Cancel", [d] { gtk_window_destroy(d); }));
        add(bar, styled(button("Approve for queue",
                               [job, d] {
                                   if (job->phase == Phase::Draft)
                                       job->set(Phase::Ready, "Approved");
                                   gtk_window_destroy(d);
                               }),
                        "suggested-action"));
        gtk_window_present(d);
    }
    void draft(string name, string cmd, string verify) {
        if (jobs.size() >= 48)
            return say("Task limit reached. Close the window to clear the queue.");
        auto *job = jobs.emplace_back(std::make_unique<Job>()).get();
        job->name = std::move(name);
        job->command = std::move(cmd);
        job->check = std::move(verify);
        auto *card = add(list, styled(column(6), "card"));
        auto *bar = add(card, row(6));
        add(bar, expand(label(to_string(jobs.size()) + "   " + job->name)));
        job->status = add(bar, label("Draft", "caption"));
        job->review = add(bar, button("Review", [this, job] { review(job); }));
        job->skip = add(bar, button("Skip", [job] {
                            if (job->phase == Phase::Draft || job->phase == Phase::Ready)
                                job->set(Phase::Skipped, "Skipped");
                        }));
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
            draft(std::move(item.name), std::move(item.command), std::move(item.check));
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
            body, label(saving ? "This saves every task, including skipped ones. Commands and checks are "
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
Queue *open_queue(GtkWindow *parent, string cwd) {
    auto *box = pad(column(10), 18);
    auto *window = dialog(parent, "Agent Workspace · Local tasks", 720, 620, box);
    auto *q = new Queue;
    g_object_set_data_full(G_OBJECT(window), "temper-tasks", q,
                           [](gpointer v) { delete static_cast<Queue *>(v); });
    q->cwd = std::move(cwd);
    q->window = window;
    auto *head = add(box, row());
    add(head, expand(label("Task queue", "title")));
    q->save = add(head, button("Save list", [q] { q->list_dialog(true); }));
    q->load = add(head, button("Load list", [q] { q->list_dialog(false); }));
    add(box, label(q->cwd, "monospace"));
    add(box, label("Closing stops the running task and discards unsaved drafts and results.", "caption"));
    auto input = [box](const char *title, int count) {
        auto *entry = add(box, gtk_entry_new());
        gtk_entry_set_placeholder_text(GTK_ENTRY(entry), title);
        gtk_entry_set_max_length(GTK_ENTRY(entry), count);
        return entry;
    };
    auto *name = input("Task name", 120);
    auto *cmd = input("Local shell command", 4096);
    auto *check = input("Verification command after success (optional)", 4096);
    q->policy =
        add(box, gtk_check_button_new_with_label("Continue with approved tasks if a command or check fails"));
    auto *bar = add(box, row());
    add(bar, button("Add draft", [q, name, cmd, check] {
            auto get = [](GtkWidget *w) { return string(gtk_editable_get_text(GTK_EDITABLE(w))); };
            auto title = get(name), script = get(cmd), test = get(check);
            if (!valid_draft({title, script, test})) {
                q->say("Enter a task name and one-line commands without controls");
                return;
            }
            auto size = q->jobs.size();
            q->draft(title, script, test);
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

void tasks(GtkWindow *parent, string cwd) {
    open_queue(parent, std::move(cwd));
}

bool queue_task_draft(GtkWindow *parent, string cwd, TaskDraft draft, TaskObserver observer) {
    if (!valid_draft(draft) || !cwd.starts_with('/') || !g_file_test(cwd.c_str(), G_FILE_TEST_IS_DIR))
        return false;
    auto *queue = open_queue(parent, std::move(cwd));
    queue->draft(std::move(draft.name), std::move(draft.command), std::move(draft.check));
    if (queue->jobs.empty())
        return false;
    queue->jobs.front()->observer = std::move(observer);
    return true;
}
} // namespace temper
