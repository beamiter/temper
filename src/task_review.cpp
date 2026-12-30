#include "task_review.hpp"
#include "diff_view.hpp"
#include "file_access.hpp"
#include "ui.hpp"
#include <memory>

namespace temper::task_review {
namespace {
using namespace std;
using namespace ui;

GtkWidget *paragraph(GtkWidget *panel, const string &text, const char *style = "caption") {
    auto *w = add(panel, label(text, style));
    gtk_label_set_wrap(GTK_LABEL(w), true);
    gtk_label_set_wrap_mode(GTK_LABEL(w), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_ellipsize(GTK_LABEL(w), PANGO_ELLIPSIZE_NONE);
    return w;
}

struct Approval : enable_shared_from_this<Approval> {
    string cwd;
    TaskDraft job;
    GtkWindow *dialog{};
    GtkWidget *separate{}, *approve{}, *hint{};
    GtkTextBuffer *text{};
    optional<task_tree::Plan> plan;
    unsigned revision = 0;
    function<void(optional<task_tree::Plan>)> accept;

    bool isolated() const { return gtk_check_button_get_active(GTK_CHECK_BUTTON(separate)); }

    void display(const string &error = {}) {
        gtk_text_buffer_set_text(text, "", -1);
        auto field = [&](const string &key, const string &value) {
            GtkTextIter end;
            gtk_text_buffer_get_end_iter(text, &end);
            gtk_text_buffer_insert_with_tags_by_name(text, &end, key.c_str(), -1, "field", nullptr);
            gtk_text_buffer_insert(text, &end, ("\n" + value + "\n").c_str(), -1);
        };
        field("Task", job.name);
        field("Command", job.command);
        if (!job.check.empty())
            field("Verify on success", job.check);
        field(isolated() ? "Source directory" : "Directory", cwd);
        if (isolated() && plan) {
            field("Base commit", plan->base);
            field("Branch", plan->branch);
            field(plan->cwd == plan->path ? "Directory · Worktree" : "Worktree", plan->path);
            if (plan->cwd != plan->path)
                field("Directory", plan->cwd);
        }
        const char *tip = "Runs in the current directory. Review includes any existing changes.";
        if (isolated())
            tip = plan ? "Starts from the commit above. Uncommitted files stay in the original directory. "
                         "The branch and worktree are kept. Commands still have your normal system access."
                       : "Checking the project and proposed worktree…";
        gtk_label_set_text(GTK_LABEL(hint), error.empty() ? tip : error.c_str());
        gtk_widget_set_sensitive(approve, !isolated() || plan.has_value());
    }

    void update() {
        ++revision;
        plan.reset();
        display();
        if (!isolated())
            return;
        struct Result {
            optional<task_tree::Plan> value;
            string error;
        };
        local::background<Result>(
            GTK_WIDGET(dialog),
            [path = cwd] {
                try {
                    return Result{task_tree::plan(path), {}};
                } catch (const exception &e) {
                    return Result{{}, e.what()};
                }
            },
            [weak = weak_from_this(), version = revision](Result result) {
                if (auto self = weak.lock(); self && self->revision == version) {
                    self->plan = std::move(result.value);
                    self->display(result.error);
                }
            });
    }
};

string conclusion(const Evidence &evidence, const task_diff::Snapshot &snapshot) {
    switch (evidence.check) {
    case TaskCheck::Failed:
        return "Verification failed";
    case TaskCheck::Cancelled:
        return "Verification cancelled";
    case TaskCheck::Inconclusive:
        return evidence.changed ? "Files changed during verification" : "Verification inconclusive";
    case TaskCheck::Passed:
        if (!snapshot.complete || snapshot.fingerprint.empty() || evidence.fingerprint.empty())
            return "Cannot confirm verification against this snapshot";
        return evidence.fingerprint == snapshot.fingerprint ? "Verification matches this snapshot"
                                                            : "Changed since verification";
    default:
        return "No verification result";
    }
}

// The dialog keeps a copy of the execution context, independent of the queue.
struct Review : enable_shared_from_this<Review> {
    Workspace workspace;
    Evidence evidence;
    GtkWindow *window{};
    GtkWidget *refresh{}, *status{}, *notice{}, *counts{}, *ack{}, *submit{}, *hint{};
    GtkTextView *view{};
    function<void(string)> accept;
    function<bool(const task_diff::Snapshot &)> capture;
    task_diff::Snapshot shown;
    GtkWidget *add_diff{}, *capture_error{};
    bool loading = false, closed = false, seen_end = false;
    struct Proof {
        string root, base, head, fingerprint;
        bool operator==(const Proof &) const = default;
    };
    optional<Proof> displayed;

    bool complete(const task_diff::Snapshot &s) const {
        return s.complete && s.notice.empty() && !s.fingerprint.empty() && !s.root.empty() &&
               !s.head.empty() && !s.base.empty() && s.base == workspace.base &&
               (!s.files || !s.patch.empty());
    }

    optional<Proof> proof(const task_diff::Snapshot &s) const {
        if (!accept || !evidence.accepted.empty() || !complete(s) || evidence.changed)
            return nullopt;
        bool verified = evidence.decision == Decision::Complete && evidence.check == TaskCheck::Passed &&
                        evidence.fingerprint == s.fingerprint;
        bool manual = evidence.decision == Decision::Accept && evidence.check == TaskCheck::NotRun;
        if (!verified && !manual)
            return nullopt;
        return Proof{s.root, s.base, s.head, s.fingerprint};
    }

    bool acknowledged() const {
        return !closed && !loading && displayed && seen_end &&
               gtk_check_button_get_active(GTK_CHECK_BUTTON(ack));
    }

    // Let GTK validate its new text layout first. A just-replaced buffer can
    // still report the last line at the end of the previous, shorter patch.
    bool pending = false;
    void schedule() {
        if (closed || loading || !displayed || seen_end || pending)
            return;
        pending = true;
        later([weak = weak_from_this()] {
            if (auto self = weak.lock()) {
                self->pending = false;
                self->progress();
            }
        });
    }
    void progress() {
        if (closed || loading || !displayed || seen_end)
            return;
        GdkRectangle viewport{}, last{};
        GtkTextIter end;
        gtk_text_view_get_visible_rect(view, &viewport);
        gtk_text_buffer_get_end_iter(gtk_text_view_get_buffer(view), &end);
        gtk_text_view_get_iter_location(view, &end, &last);
        if (last.height < 1 || last.y + last.height > viewport.y + viewport.height)
            return;
        seen_end = true;
        gtk_widget_set_sensitive(ack, true);
        gtk_label_set_text(GTK_LABEL(hint),
                           "Confirm only after reviewing all changes. Files will be checked again.");
    }

    void add_to_context() {
        if (closed || loading || !capture || shown.patch.empty())
            return;
        // The callback can close either window. Keep both the callable and
        // the displayed bytes alive and block reentrant refresh or approval.
        loading = true;
        gtk_widget_set_sensitive(add_diff, false);
        auto send = exchange(capture, {});
        bool added = send(shown);
        if (closed)
            return;
        if (added)
            return gtk_window_destroy(window);
        capture = std::move(send);
        loading = false;
        gtk_widget_set_sensitive(add_diff, true);
        visible(capture_error, true);
        schedule();
    }

    void render(task_diff::Snapshot snapshot, bool stale) {
        auto result = conclusion(evidence, snapshot);
        if (!evidence.accepted.empty()) {
            result += "    ·    ";
            result += !complete(snapshot)                         ? "Cannot confirm recorded review"
                      : evidence.accepted == snapshot.fingerprint ? "Matches recorded review"
                                                                  : "Changed since recorded review";
        }
        gtk_label_set_text(GTK_LABEL(status), result.c_str());
        auto warning = snapshot.notice;
        if (stale)
            warning = "Review not recorded. The snapshot changed or could not be confirmed. Review again. " +
                      warning;
        gtk_label_set_text(GTK_LABEL(notice), warning.c_str());
        visible(notice, !warning.empty());
        string summary = to_string(snapshot.files) + (snapshot.files == 1 ? " file" : " files") + "    +" +
                         to_string(snapshot.added) + "   −" + to_string(snapshot.removed);
        if (!snapshot.complete)
            summary += "    ·    Incomplete";
        gtk_label_set_text(GTK_LABEL(counts), summary.c_str());
        string prefix = "Directory    " + workspace.cwd + "\n";
        if (workspace.tree)
            prefix += "Branch       " + workspace.tree->branch + "\n";
        prefix += "Base commit  " + workspace.base + "\n";
        if (!snapshot.head.empty())
            prefix += "Current HEAD " + snapshot.head + "\n";
        if (!evidence.accepted.empty())
            prefix += "Reviewed     " + evidence.accepted + "\n";
        displayed = proof(snapshot);
        prefix += "\n";
        if (snapshot.complete && snapshot.patch.empty())
            prefix += "No changes since the task started.";
        display_diff(gtk_text_view_get_buffer(view), prefix + snapshot.patch);
        if (capture && !snapshot.patch.empty()) {
            shown = std::move(snapshot);
            gtk_widget_set_sensitive(add_diff, true);
        }
        reset_diff_position(view);
        gtk_widget_set_sensitive(refresh, true);
        loading = false;
        if (ack) {
            gtk_label_set_text(GTK_LABEL(hint), displayed
                                                    ? "Read the changes to the end to enable confirmation."
                                                    : "This snapshot cannot be confirmed.");
            schedule();
        }
    }

    void reload(bool confirm = false) {
        if (closed || loading || (confirm && !acknowledged()))
            return;
        loading = true;
        auto expected = confirm ? displayed : nullopt;
        displayed.reset();
        if (add_diff) {
            shown = {};
            gtk_widget_set_sensitive(add_diff, false);
            visible(capture_error, false);
        }
        seen_end = false;
        if (ack) {
            gtk_widget_set_sensitive(ack, false);
            gtk_check_button_set_active(GTK_CHECK_BUTTON(ack), false);
            gtk_widget_set_sensitive(submit, false);
            gtk_label_set_text(GTK_LABEL(hint), "");
        }
        gtk_widget_set_sensitive(refresh, false);
        gtk_label_set_text(GTK_LABEL(status),
                           confirm ? "Rechecking the reviewed snapshot…" : "Checking the task directory…");
        gtk_label_set_text(GTK_LABEL(counts), "");
        visible(notice, false);
        local::background<task_diff::Snapshot>(
            GTK_WIDGET(window), [context = workspace] { return inspect(context); },
            [weak = weak_from_this(), expected](task_diff::Snapshot result) {
                auto self = weak.lock();
                if (!self || self->closed)
                    return;
                if (!expected || self->proof(result) != expected)
                    return self->render(std::move(result), expected.has_value());
                auto done = exchange(self->accept, {});
                gtk_window_destroy(self->window);
                done(std::move(result.fingerprint));
            });
    }
};
} // namespace

void approve(GtkWindow *parent, const string &cwd, const TaskDraft &draft,
             function<void(optional<task_tree::Plan>)> accept) {
    auto app = make_shared<Approval>();
    app->cwd = cwd;
    app->job = draft;
    app->accept = std::move(accept);
    auto *body = pad(column(10), 16);
    auto *window = app->dialog = dialog(parent, "Review task", 720, 565, body);
    app->separate = add(body, gtk_check_button_new_with_label("Use a separate Git worktree"));
    gtk_check_button_set_active(GTK_CHECK_BUTTON(app->separate), draft.isolated);
    auto *preview = gtk_text_view_new();
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(preview), true);
    gtk_text_view_set_editable(GTK_TEXT_VIEW(preview), false);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(preview), GTK_WRAP_WORD_CHAR);
    app->text = gtk_text_view_get_buffer(GTK_TEXT_VIEW(preview));
    gtk_text_buffer_create_tag(app->text, "field", "weight", PANGO_WEIGHT_BOLD, "foreground", "#8cc4ff",
                               "pixels-above-lines", 7, nullptr);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(preview), 12);
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(preview), 12);
    gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(preview), 10);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(preview), false);
    add(body, scroll(preview));
    app->hint = paragraph(body, "");
    paragraph(body, "Runs locally with /bin/sh. An active queue continues in order.");
    auto *bar = add(body, row());
    auto *cancel = add(bar, button("Cancel", [window] { gtk_window_destroy(window); }));
    add(bar, expand(label("")));
    app->approve = add(bar, styled(button("Approve for queue",
                                          [app] {
                                              if (app->isolated() && !app->plan)
                                                  return;
                                              app->accept(app->plan);
                                              gtk_window_destroy(app->dialog);
                                          }),
                                   "suggested-action"));
    connect(app->separate, "toggled", [app] { app->update(); });
    gtk_window_present(window);
    gtk_widget_grab_focus(cancel);
    app->update();
}

task_diff::Snapshot inspect(const Workspace &workspace) {
    task_diff::Snapshot result;
    if (workspace.base.empty()) {
        result.notice = "This task has no starting commit.";
        return result;
    }
    try {
        if (workspace.tree)
            task_tree::validate(*workspace.tree);
        result = task_diff::inspect(workspace.cwd, workspace.base);
        if (!result.root.empty() && result.root != workspace.root && result.root + "/" != workspace.root &&
            workspace.root + "/" != result.root) {
            result = {};
            result.notice = "The project directory has changed. Review unavailable.";
        }
        if (workspace.tree)
            task_tree::validate(*workspace.tree);
    } catch (const exception &e) {
        result = {};
        result.notice = e.what();
    }
    return result;
}

void changes(GtkWindow *parent, const string &name, Workspace workspace, Evidence evidence,
             function<void(string)> accept, function<bool(const task_diff::Snapshot &)> capture) {
    auto review = make_shared<Review>();
    review->workspace = std::move(workspace);
    review->evidence = std::move(evidence);
    auto *panel = pad(column(8), 14);
    auto *window = review->window = dialog(parent, "Task changes", 900, 620, panel);
    auto *bar = add(panel, row());
    add(bar, expand(label(name, "title")));
    if (capture) {
        review->capture = std::move(capture);
        review->add_diff =
            add(bar, button(
                         "Add captured diff to context", [review] { review->add_to_context(); },
                         "Use the displayed patch without refreshing or approving it"));
        gtk_widget_set_sensitive(review->add_diff, false);
    }
    review->counts = add(bar, label("", "caption"));
    review->refresh = add(bar, button("Refresh", [review] { review->reload(); }));
    review->status = add(panel, label("", "heading"));
    review->notice = paragraph(panel, "", "bad");
    if (review->capture) {
        review->capture_error =
            paragraph(panel, "Could not add the diff. Check the target task or draft capacity.", "bad");
        visible(review->capture_error, false);
    }
    if (!review->workspace.tree)
        paragraph(panel, "This directory can include edits made before or outside the task.");
    review->view = diff_view(panel);
    connect(GTK_WIDGET(window), "unmap", [review] {
        review->closed = true;
        review->accept = {};
        review->capture = {};
    });
    if (accept && review->evidence.decision != Decision::None && review->evidence.accepted.empty()) {
        review->accept = std::move(accept);
        bool verified = review->evidence.decision == Decision::Complete;
        paragraph(panel, verified
                             ? "Completion records this review in the queue. No files will be changed."
                             : "No verification command. Acceptance records this review in the queue only.");
        review->hint = paragraph(panel, "");
        auto *buttons = add(panel, row());
        review->ack = add(buttons, expand(gtk_check_button_new_with_label("I reviewed the entire snapshot")));
        add(buttons, button("Cancel", [window] { gtk_window_destroy(window); }));
        review->submit = add(buttons, styled(button(verified ? "Complete" : "Accept reviewed work",
                                                    [review] { review->reload(true); }),
                                             "suggested-action"));
        connect(review->ack, "toggled", [review] {
            if (!review->closed)
                gtk_widget_set_sensitive(review->submit, review->acknowledged());
        });
        gtk_text_view_set_wrap_mode(review->view, GTK_WRAP_CHAR);
        auto *adjustment = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(review->view));
        for (auto signal : {"changed", "value-changed"})
            g_signal_connect_data(
                adjustment, signal, G_CALLBACK(+[](GtkAdjustment *, gpointer data) {
                    if (auto state = static_cast<weak_ptr<Review> *>(data)->lock())
                        state->schedule();
                }),
                new weak_ptr<Review>(review),
                [](gpointer data, GClosure *) { delete static_cast<weak_ptr<Review> *>(data); },
                G_CONNECT_DEFAULT);
    } else
        paragraph(panel,
                  "Read-only comparison with the starting commit. Refresh to check for subsequent edits.");
    gtk_window_present(window);
    review->reload();
}

void retained(GtkWindow *parent, const string &cwd, OpenTaskShell open) {
    auto *panel = pad(column(10), 16);
    auto *window = dialog(parent, "Task worktrees", 760, 500, panel);
    add(panel, label("Task worktrees", "title"));
    add(panel, label(cwd, "monospace"));
    auto *status = paragraph(panel, "Looking for task worktrees in this repository…");
    auto *list = column(8);
    add(panel, scroll(list));
    auto *foot = add(panel, row());
    add(foot, expand(label("Commands, logs and verification results are not retained.", "caption")));
    add(foot, button("Close", [window] { gtk_window_destroy(window); }));
    gtk_window_present(window);

    struct Found {
        vector<task_tree::Plan> trees;
        string error;
    };
    local::background<Found>(
        GTK_WIDGET(window),
        [cwd] {
            try {
                return Found{task_tree::retained(cwd), {}};
            } catch (const exception &e) {
                return Found{{}, e.what()};
            }
        },
        [window, parent, list, status, open = std::move(open)](Found found) {
            if (found.trees.empty()) {
                gtk_label_set_text(GTK_LABEL(status),
                                   found.error.empty()
                                       ? "No retained task worktrees available in this repository."
                                       : found.error.c_str());
                return;
            }
            gtk_label_set_text(
                GTK_LABEL(status),
                "Up to 48 recent worktrees. Changes are compared with the original base commit.");
            for (const auto &plan : found.trees) {
                auto *card = add(list, styled(column(6), "card"));
                auto *bar = add(card, row());
                auto *branch = add(bar, expand(label(plan.branch, "heading")));
                gtk_widget_set_tooltip_text(branch, plan.branch.c_str());
                add(bar, button("Changes", [window, plan] {
                        changes(window, plan.branch, {plan.cwd, plan.path, plan.base, plan}, {});
                    }));
                if (open) {
                    add(bar, button("Open terminal", [window, parent, open, plan, status] {
                            try {
                                task_tree::validate(plan);
                                open(plan.cwd, task_tree::directory_fd(plan));
                                gtk_window_set_modal(parent, false);
                                gtk_window_destroy(window);
                            } catch (const exception &e) {
                                gtk_label_set_text(GTK_LABEL(status), e.what());
                            }
                        }));
                }
                auto *path = paragraph(card, plan.path, "monospace");
                gtk_label_set_selectable(GTK_LABEL(path), true);
                auto *base = add(card, label("Base commit    " + plan.base, "caption"));
                gtk_label_set_selectable(GTK_LABEL(base), true);
            }
        });
}

} // namespace temper::task_review
