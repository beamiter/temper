#include "tasks.hpp"
#include "eva_dialogue.hpp"
#include "file_access.hpp"
#include "task_context.hpp"
#include "task_evidence.hpp"
#include "task_history.hpp"
#include "task_review.hpp"
#include "ui.hpp"

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <memory>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace temper {
namespace {
using namespace ui;
using std::string;
using std::to_string;
using Phase = TaskPhase;

bool matches_directory(int fd, const string &path) {
    struct stat pin{}, current{};
    return fd >= 0 && !fstat(fd, &pin) && !stat(path.c_str(), &current) && current.st_dev == pin.st_dev &&
           current.st_ino == pin.st_ino;
}

struct Job : TaskDraft {
    Phase phase = Phase::Draft;
    TaskCheck validation = TaskCheck::NotRun;
    TaskObserver observer;
    task_evidence::Log validation_log;
    const string run = take(g_uuid_string_random());
    std::shared_ptr<materials::Packet> context = std::make_shared<materials::Packet>();
    task_evidence::Origin origin() const { return {name, run, attempts}; }
    GtkWidget *materials{}, *add_log{}, *save_result{};
    int64_t saved = 0;
    task_review::Workspace workspace;
    string fingerprint, accepted;
    bool changed = false, succeeded = false, hidden = false;
    unsigned attempts = 0, identity = 0;
    local::Fd directory{-1};
    GtkWidget *card{}, *actions{}, *validate{}, *archive{}, *number{};
    bool terminal() const {
        return phase == Phase::Passed || phase == Phase::Failed || phase == Phase::Stopped ||
               phase == Phase::Skipped;
    }
    bool can_verify() const {
        return succeeded && terminal() && !hidden && !check.empty() && accepted.empty();
    }
    bool same_directory() const {
        if (workspace.tree)
            return true; // task_tree::validate checks path, identity and branch before launch.
        return matches_directory(directory.fd, workspace.cwd);
    }
    task_review::Decision decision() const {
        using task_review::Decision;
        if (!succeeded || !terminal() || hidden || !accepted.empty() || workspace.base.empty())
            return Decision::None;
        if (check.empty() && validation == TaskCheck::NotRun)
            return Decision::Accept;
        if (!check.empty() && validation == TaskCheck::Passed && !changed && !fingerprint.empty())
            return Decision::Complete;
        return Decision::None;
    }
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
        if (phase == Phase::Checking && value != Phase::Checking)
            validation_log.finish();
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
        if (observer) {
            auto notify = terminal() ? std::exchange(observer, {}) : observer;
            notify(phase, validation);
        }
    }
    void append(const string &message) {
        auto *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(log));
        GtkTextIter end;
        gtk_text_buffer_get_end_iter(buffer, &end);
        gtk_text_buffer_insert(buffer, &end, message.c_str(), -1);
        // Keep recent attempts bounded even when the user requests many checks.
        int count = gtk_text_buffer_get_char_count(buffer);
        if (count > 384 * 1024) {
            GtkTextIter start, keep;
            gtk_text_buffer_get_start_iter(buffer, &start);
            gtk_text_buffer_get_iter_at_offset(buffer, &keep, count - 256 * 1024);
            gtk_text_buffer_delete(buffer, &start, &keep);
            gtk_text_buffer_insert(buffer, &start, "[Earlier output truncated]\n", -1);
            gtk_text_buffer_get_end_iter(buffer, &end);
        }
        gtk_text_view_scroll_to_iter(GTK_TEXT_VIEW(log), &end, 0, false, 0, 0);
    }
};

struct Queue {
    GtkWindow *window{};
    GtkWidget *list{}, *start{}, *stop{}, *message{};
    GtkWidget *policy{}, *load{}, *save{}, *history{};
    bool manual = false, hidden = false;
    unsigned last_id = 0;
    std::shared_ptr<int> lifetime = std::make_shared<int>(0);
    string cwd;
    OpenTaskShell open_shell;
    string directory_id;
    GtkWidget *results{};
    std::weak_ptr<EvaChannel> channel;
    // Stop and a subsequent Start must not allow an old worker to launch a command.
    unsigned revision = 0;
    std::vector<std::unique_ptr<Job>> jobs;
    Job *current = nullptr;
    GPid child = 0;
    int fd = -1;
    guint timer = 0;
    bool clipped = false;

    void say(const string &s) { gtk_label_set_text(GTK_LABEL(message), s.c_str()); }
    Job *find(unsigned id) const {
        for (auto &job : jobs)
            if (job->identity == id)
                return job.get();
        return nullptr;
    }
    void update() {
        size_t count = std::ranges::count_if(jobs, [](const auto &job) { return job->hidden; });
        if (!count)
            hidden = false;
        visible(history, count > 0);
        gtk_button_set_label(GTK_BUTTON(history),
                             hidden ? "Back to tasks" : ("Hidden tasks (" + to_string(count) + ")").c_str());
        gtk_widget_set_sensitive(history, !current);
        gtk_widget_set_sensitive(results, !current);
        gtk_widget_set_sensitive(start, !hidden && !current);
        for (auto &item : jobs) {
            auto &job = *item;
            visible(job.card, job.hidden == hidden);
            visible(job.validate, job.can_verify());
            visible(job.actions, job.terminal());
            bool show_context = job.terminal() && !job.hidden && job.phase != Phase::Skipped;
            visible(job.materials, show_context);
            visible(job.save_result, show_context);
            visible(job.add_log, show_context && !job.validation_log.bytes.empty() &&
                                     !job.validation_log.captured.empty());
            gtk_widget_set_sensitive(job.actions, !current);
            gtk_button_set_label(GTK_BUTTON(job.archive), job.hidden ? "Restore" : "Hide");
            if (job.shell)
                gtk_widget_set_sensitive(job.shell, !job.hidden);
        }
    }
    void archive_job(Job &job) {
        if (current || !job.terminal() || job.hidden != hidden)
            return;
        ++revision;
        job.hidden = !job.hidden;
        hidden = false;
        update();
        if (!job.hidden)
            gtk_widget_grab_focus(job.archive);
        say(job.hidden ? "Task hidden. Open Hidden tasks to restore it." : "Restored · " + job.name);
    }
    void idle(const string &s) {
        ++revision;
        current = nullptr;
        manual = false;
        gtk_widget_set_sensitive(policy, true);
        gtk_widget_set_sensitive(load, true);
        gtk_widget_set_sensitive(save, !jobs.empty());
        gtk_widget_set_sensitive(stop, false);
        update();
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
            if (current->phase == Phase::Checking) {
                current->validation_log.bytes.append(bytes, keep);
                current->validation_log.clipped |= keep < size_t(count);
            }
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
        } else if (!job.same_directory()) {
            return fail("Task directory changed. No command was started.");
        }
        struct Prepared {
            task_review::Workspace workspace;
            string error, notice{};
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
                        if (!context.root.empty() && context.base.empty())
                            return Prepared{std::move(context), {}, baseline.notice};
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
                if (!result.notice.empty())
                    current->append("Review: " + result.notice + "\n");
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
        } else {
            if (!current->same_directory())
                return fail("Task directory changed. No command was started.");
            directory = "/proc/self/fd/" + to_string(current->directory.fd);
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
        if (manual)
            return idle("Verification finished. Start to continue the queue.");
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
                if (!current->same_directory() || fingerprint.empty() || current->fingerprint.empty()) {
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

    void begin_check() {
        ++current->attempts;
        current->validation_log = {};
        gtk_label_set_text(GTK_LABEL(current->number),
                           ("Check " + to_string(current->attempts) + " · ").c_str());
        visible(current->number, true);
        current->validation = TaskCheck::Running;
        current->fingerprint.clear();
        current->changed = false;
        current->append("\nCheck " + to_string(current->attempts) + "\n");
        current->set(Phase::Checking, "Preparing check…");
        update();
        if (!current->same_directory())
            return fail("The task directory has changed. Verification was not started.");
        if (current->workspace.base.empty())
            launch(true);
        else
            capture(false);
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
            if (!manual && code > 0 && gtk_check_button_get_active(GTK_CHECK_BUTTON(policy))) {
                current = nullptr;
                run();
            } else
                idle("Paused after failure. Start to continue.");
        } else if (!verifying) {
            current->succeeded = true;
            if (current->check.empty())
                passed("Passed");
            else
                begin_check();
        } else if (!current->same_directory()) {
            current->validation = TaskCheck::Inconclusive;
            passed("Check exited 0 · directory changed");
        } else if (!current->workspace.base.empty()) {
            current->validation = TaskCheck::Running;
            capture(true);
        } else if (!current->workspace.root.empty()) {
            current->validation = TaskCheck::Inconclusive;
            passed("Check exited 0 · missing Git baseline");
        } else {
            passed("Check passed");
        }
        return false;
    }
    void busy(Job *job) {
        current = job;
        gtk_widget_set_sensitive(policy, false);
        gtk_widget_set_sensitive(load, false);
        gtk_widget_set_sensitive(save, false);
        gtk_widget_set_sensitive(stop, true);
        update();
    }
    void run() {
        if (current || hidden)
            return;
        for (auto &item : jobs) {
            if (item->phase == Phase::Draft)
                return idle("Review or skip the next draft");
            if (item->phase != Phase::Ready)
                continue;
            busy(item.get());
            say("Running · " + current->name);
            prepare();
            return;
        }
        idle("No pending tasks");
    }

    void verify(Job &job) {
        if (current || !job.can_verify())
            return;
        auto *body = pad(column(12), 18);
        auto *prompt = dialog(window, "Run verification again?", 590, 360, body);
        add(body, label(job.name, "title"));
        add(body, label("Runs only this check with /bin/sh. The queue stays paused.", "caption"));
        auto *view = GTK_TEXT_VIEW(gtk_text_view_new());
        gtk_text_view_set_editable(view, false);
        gtk_text_view_set_cursor_visible(view, false);
        gtk_text_view_set_monospace(view, true);
        gtk_text_view_set_wrap_mode(view, GTK_WRAP_WORD_CHAR);
        const string details =
            "Directory\n" + job.workspace.cwd + "\n\nCheck " + to_string(job.attempts + 1) + "\n" + job.check;
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(view), details.c_str(), -1);
        add(body, scroll(GTK_WIDGET(view)));
        auto *bar = add(body, row());
        auto *cancel = add(bar, button("Cancel", [prompt] { gtk_window_destroy(prompt); }));
        add(bar, expand(label("")));
        add(bar, button("Run verification", [this, weak = std::weak_ptr(lifetime), prompt, id = job.identity,
                                             version = revision] {
                if (weak.expired() || current || version != revision)
                    return;
                auto *item = find(id);
                if (!item || !item->can_verify())
                    return;
                ++revision;
                manual = true;
                busy(item);
                say("Verifying · " + item->name);
                gtk_window_destroy(prompt);
                begin_check();
            }));
        gtk_window_present(prompt);
        gtk_widget_grab_focus(cancel);
    }

    void save_outcome(Job &job) {
        if (current || !job.terminal() || job.phase == Phase::Skipped || job.hidden)
            return;
        task_history::Record record;
        record.id = job.run;
        record.name = job.name;
        record.phase = job.phase;
        record.check = job.validation;
        record.attempts = job.attempts;
        record.changed = job.changed;
        record.isolated = job.isolated;
        record.base = job.workspace.base;
        if (job.isolated) {
            if (const auto &tree = job.workspace.tree; tree && !record.base.empty()) {
                record.root = tree->root;
                record.path = tree->path;
                record.branch = tree->branch;
            }
        } else {
            record.root = job.workspace.root;
        }
        record.fingerprint = job.fingerprint;
        record.accepted = job.accepted;
        record.directory_id = directory_id;
        record.saved = job.saved;
        try {
            if (directory_id.empty() || task_history::directory_id(cwd) != directory_id)
                return say("This queue's directory has changed. Result not saved.");
            // A user may have deleted their copy in History. A new confirmation
            // may create one again, but cannot overwrite a concurrent edit.
            if (record.saved && std::ranges::none_of(task_history::list(cwd), [&](const auto &entry) {
                    return entry.id == record.id;
                }))
                record.saved = 0;
        } catch (const std::exception &e) {
            return say(e.what());
        }
        task_history::confirm(
            window, cwd, std::move(record),
            [this, weak = std::weak_ptr(lifetime), id = job.identity](const task_history::Record &stored) {
                if (weak.expired())
                    return;
                if (auto *item = find(id); item && item->run == stored.id) {
                    item->saved = stored.saved;
                    say("Saved in History · " + item->name);
                }
            });
    }

    bool context(Job &job, materials::Item item = {}) {
        if (current || job.hidden || !job.terminal() || job.phase == Phase::Skipped)
            return false;
        if (!item.kind.empty() && !task_evidence::append(*job.context, std::move(item))) {
            say("Open Context and remove a material first. The limit is 16.");
            return false;
        }
        task_context::Transfer transfer;
        if (auto active = channel.lock(); active && active->active() && !job.context->project.empty()) {
            transfer = [this, weak = std::weak_ptr(lifetime), id = job.identity,
                        version = revision](GtkWindow *parent, const materials::Packet &draft) {
                if (weak.expired() || current || version != revision)
                    return false;
                auto *item = find(id);
                auto original = channel.lock();
                return item && !item->hidden && item->context.get() == &draft && original &&
                       original->active() && original->context().project_id == draft.project &&
                       eva_dialogue_materials(parent, original, draft);
            };
        }
        task_context::show(window, job.name, job.context, std::move(transfer));
        return true;
    }

    void changes(Job &job) {
        using task_review::Decision;
        auto decision = current ? Decision::None : job.decision();
        auto accept = [this, weak = std::weak_ptr(lifetime), id = job.identity, version = revision,
                       decision](string fingerprint) {
            if (weak.expired() || current || version != revision || decision == Decision::None ||
                fingerprint.empty())
                return;
            auto *item = find(id);
            if (!item || item->decision() != decision || !item->same_directory() ||
                (decision == Decision::Complete && fingerprint != item->fingerprint))
                return say("Task changed. Review the changes again.");
            ++revision;
            item->accepted = std::move(fingerprint);
            string summary = decision == Decision::Complete ? "Completed" : "Accepted after review";
            item->describe(summary);
            item->append("\n" + summary + " · " + item->accepted + "\n");
            say(summary + " · " + item->name);
            update();
        };
        std::function<bool(const task_diff::Snapshot &)> capture;
        if (!current && !job.hidden && job.terminal()) {
            capture = [this, weak = std::weak_ptr(lifetime), id = job.identity,
                       version = revision](const task_diff::Snapshot &snapshot) {
                if (weak.expired() || current || version != revision || snapshot.patch.empty())
                    return false;
                auto *item = find(id);
                return item && context(*item, task_evidence::diff(item->origin(), snapshot));
            };
        }
        task_review::changes(window, job.name, job.workspace,
                             {job.validation, job.fingerprint, job.changed, decision, job.accepted},
                             std::move(accept), std::move(capture));
    }

    void review(Job *job) {
        // Keep the directory shown in the dialog pinned even while earlier jobs run.
        auto pin = std::make_shared<local::Fd>(open(cwd.c_str(), O_PATH | O_DIRECTORY | O_CLOEXEC));
        if (pin->fd < 0)
            return say("The task directory is unavailable.");
        task_review::approve(window, cwd, *job,
                             [this, weak = std::weak_ptr(lifetime), id = job->identity,
                              pin](std::optional<task_tree::Plan> plan) {
                                 if (weak.expired())
                                     return;
                                 auto *item = find(id);
                                 if (!item || item->phase != Phase::Draft)
                                     return;
                                 if (!matches_directory(pin->fd, cwd))
                                     return say("Directory changed. Review the task again.");
                                 if (!plan)
                                     item->directory.fd = std::exchange(pin->fd, -1);
                                 item->isolated = plan.has_value();
                                 item->workspace.tree = std::move(plan);
                                 item->show_mode();
                                 item->set(Phase::Ready, "Approved");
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
        hidden = false;
        job->identity = ++last_id;
        job->context->conversation = "temper-" + job->run;
        if (auto original = channel.lock(); original && original->active() && original->extended())
            job->context->project = original->context().project_id;
        auto *card = job->card = add(list, styled(column(8), "card"));
        auto *bar = add(card, row(6));
        add(bar, expand(label(to_string(jobs.size()) + "   " + job->name)));
        job->mode = add(bar, label("", "caption"));
        add(bar, gtk_separator_new(GTK_ORIENTATION_VERTICAL));
        job->show_mode();
        job->number = add(bar, label("", "caption"));
        visible(job->number, false);
        job->status = add(bar, label("Draft", "caption"));
        job->changes = add(bar, button("Changes", [this, job] { changes(*job); }));
        visible(job->changes, false);
        if (open_shell) {
            job->shell = add(bar, button("Open terminal", [this, job] { terminal(job); }));
            visible(job->shell, false);
        }
        job->review = add(bar, button("Review", [this, job] { review(job); }));
        job->skip = add(bar, button("Skip", [this, job] {
                            if (job->phase == Phase::Draft || job->phase == Phase::Ready)
                                job->set(Phase::Skipped, "Skipped");
                            update();
                        }));
        job->actions = add(card, row());
        job->validate = add(job->actions, button(
                                              "Validate", [this, job] { verify(*job); },
                                              "Review and run only the verification command"));
        job->archive = add(job->actions, button("Hide", [this, job] { archive_job(*job); }));
        job->materials = add(job->actions, button("Context", [this, job] { context(*job); }));
        job->add_log = add(job->actions, button("Add captured validation log to context", [this, job] {
                               const auto &log = job->validation_log;
                               if (!log.bytes.empty() && !log.captured.empty())
                                   context(*job, task_evidence::validation(
                                                     job->origin(), log, job->validation, job->fingerprint));
                           }));
        job->save_result = add(
            job->actions,
            button(
                "Save result…", [this, job] { save_outcome(*job); },
                "Review the outcome to keep in local history. Commands and output stay out of this record."));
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
        update();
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
    try {
        q->directory_id = task_history::directory_id(q->cwd);
    } catch (const std::exception &) {
        // Opening an unsaved queue should not depend on history availability.
    }
    auto *head = add(box, row());
    add(head, expand(label("Task queue", "title")));
    q->results =
        add(head,
            button(
                "History",
                [q] {
                    if (q->current)
                        return;
                    try {
                        if (q->directory_id.empty() || task_history::directory_id(q->cwd) != q->directory_id)
                            return q->say("Reopen the queue in the original directory to view its history.");
                        task_history::browser(q->window, q->cwd);
                    } catch (const std::exception &e) {
                        q->say(e.what());
                    }
                },
                "View results saved for this directory. Nothing runs from history."));
    q->history = add(head, button("Hidden tasks", [q] {
                         if (q->current)
                             return;
                         q->hidden = !q->hidden;
                         ++q->revision;
                         q->update();
                         q->say(q->hidden ? "Hidden tasks · Restore to continue" : "Task queue");
                     }));
    add(head, button(
                  "Worktrees", [q] { task_review::retained(q->window, q->cwd, q->open_shell); },
                  "Find task branches and review changes from their starting commit"));
    q->save = add(head, button("Save list", [q] { q->list_dialog(true); }));
    q->load = add(head, button("Load list", [q] { q->list_dialog(false); }));
    add(box, label(q->cwd, "monospace"));
    add(box, label("Closing stops tasks. Only saved results, worktrees and branches are kept.", "caption"));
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

void tasks(GtkWindow *parent, string cwd, OpenTaskShell open, std::shared_ptr<EvaChannel> channel) {
    open_queue(parent, std::move(cwd), std::move(open))->channel = channel;
}

bool queue_task_draft(GtkWindow *parent, string cwd, TaskDraft draft, TaskObserver observer,
                      std::shared_ptr<EvaChannel> channel) {
    if (!valid_draft(draft) || !cwd.starts_with('/') || !g_file_test(cwd.c_str(), G_FILE_TEST_IS_DIR))
        return false;
    auto *queue = open_queue(parent, std::move(cwd));
    queue->channel = channel;
    queue->draft(std::move(draft));
    if (queue->jobs.empty())
        return false;
    queue->jobs.front()->observer = std::move(observer);
    return true;
}
} // namespace temper
