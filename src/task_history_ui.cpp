#include "file_access.hpp"
#include "task_history.hpp"
#include "ui.hpp"
#include <algorithm>
#include <stdexcept>

namespace temper::task_history {
namespace {
using namespace std;
using namespace ui;

GtkWidget *paragraph(GtkWidget *parent, const string &text, const char *style = "caption") {
    auto *w = add(parent, label(text, style));
    gtk_label_set_wrap(GTK_LABEL(w), true);
    gtk_label_set_wrap_mode(GTK_LABEL(w), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_ellipsize(GTK_LABEL(w), PANGO_ELLIPSIZE_NONE);
    return w;
}

string timestamp(int64_t saved) {
    g_autoptr(GDateTime) time = g_date_time_new_from_unix_local(saved / G_USEC_PER_SEC);
    return time ? take(g_date_time_format(time, "%Y-%m-%d %H:%M:%S %Z")) : "Unknown date";
}

string outcome(const Record &r) {
    string text;
    switch (r.phase) {
    case TaskPhase::Passed:
        text = "Passed";
        break;
    case TaskPhase::Failed:
        text = "Failed";
        break;
    case TaskPhase::Stopped:
        text = "Stopped";
        break;
    case TaskPhase::Skipped:
        text = "Skipped";
        break;
    default:
        text = "Unfinished";
        break;
    }
    text += "   ·   ";
    switch (r.check) {
    case TaskCheck::NotRun:
        text += "No check run";
        break;
    case TaskCheck::Passed:
        text += "Check passed";
        break;
    case TaskCheck::Failed:
        text += "Check failed";
        break;
    case TaskCheck::Cancelled:
        text += "Check cancelled";
        break;
    case TaskCheck::Inconclusive:
        text += r.changed ? "Files changed during check" : "Check inconclusive";
        break;
    default:
        text += "Check pending";
        break;
    }
    if (r.attempts)
        text += " (" + to_string(r.attempts) + (r.attempts == 1 ? " attempt)" : " attempts)");
    if (!r.accepted.empty())
        text += r.check == TaskCheck::Passed ? "   ·   Completed" : "   ·   Accepted after review";
    return text;
}

string details(const Record &r) {
    string text = string(r.isolated ? "Separate worktree" : "Current directory") + "\nTask ID    " + r.id;
    auto field = [&](const char *key, const string &value) {
        if (!value.empty())
            text += string("\n") + key + "    " + value;
    };
    field("Directory ID", r.directory_id);
    field("Repository", r.root);
    field("Base commit", r.base);
    field("Branch", r.branch);
    field("Worktree", r.path);
    field("Check fingerprint", r.fingerprint);
    field("Reviewed fingerprint", r.accepted);
    return text;
}

using Stored = function<void(const Record &)>;
struct Prompt : enable_shared_from_this<Prompt> {
    GtkWindow *window{};
    GtkWidget *actions{}, *message{};
    bool saving = false, busy = false, closed = false;
    Stored done;

    void submit(const string &cwd, const Record &record) {
        if (closed || busy)
            return;
        busy = true;
        gtk_widget_set_sensitive(actions, false);
        gtk_widget_remove_css_class(message, "bad");
        gtk_label_set_text(GTK_LABEL(message), saving ? "Saving…" : "Deleting…");
        struct Result {
            Record record;
            string error;
        };
        local::background<Result>(
            GTK_WIDGET(window),
            [cwd, record, saving = saving] {
                try {
                    if (saving)
                        return Result{save(cwd, record), {}};
                    erase(cwd, record);
                    return Result{record, {}};
                } catch (const exception &e) {
                    return Result{{}, e.what()};
                }
            },
            [weak = weak_from_this()](Result result) {
                auto self = weak.lock();
                if (!self || self->closed)
                    return;
                if (!result.error.empty()) {
                    self->busy = false;
                    gtk_widget_set_sensitive(self->actions, true);
                    gtk_widget_add_css_class(self->message, "bad");
                    gtk_label_set_text(GTK_LABEL(self->message), result.error.c_str());
                    return;
                }
                auto done = std::move(self->done);
                gtk_window_destroy(self->window);
                if (done)
                    done(result.record);
            });
    }
};

void prompt(GtkWindow *parent, const string &cwd, Record record, Stored done, bool saving) {
    auto self = make_shared<Prompt>();
    self->done = std::move(done);
    self->saving = saving;
    auto *panel = pad(column(10), 16);
    auto *window = self->window =
        dialog(parent, saving ? "Save task result" : "Delete task result", 700, 520, panel);
    paragraph(panel, record.name, "title");
    paragraph(panel, outcome(record), "heading");
    if (record.saved)
        paragraph(panel, "Saved " + timestamp(record.saved));
    if (saving) {
        paragraph(panel, record.saved
                             ? "Replace only this task’s previously saved result and update its timestamp."
                             : "Save this result and its timestamp locally for this directory.");
        paragraph(panel, "Includes the name, outcome, checks and metadata below. No commands, context, "
                         "output, patches or reusable approvals are saved.");
    } else
        paragraph(panel, "Delete only this saved result? This cannot be undone. The queue, files and "
                         "branches are unaffected.");
    string error;
    try {
        if (record.directory_id.empty() && !record.saved && saving)
            record.directory_id = directory_id(cwd);
    } catch (const exception &e) {
        error = e.what();
    }
    auto *view = GTK_TEXT_VIEW(gtk_text_view_new());
    gtk_text_view_set_editable(view, false);
    gtk_text_view_set_cursor_visible(view, false);
    gtk_text_view_set_monospace(view, true);
    gtk_text_view_set_wrap_mode(view, GTK_WRAP_CHAR);
    gtk_text_view_set_left_margin(view, 10);
    gtk_text_view_set_top_margin(view, 8);
    auto text = "Directory    " + cwd + "\n" + details(record);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(view), text.c_str(), -1);
    add(panel, scroll(GTK_WIDGET(view)));
    self->message = paragraph(panel, error, "bad");
    auto *bar = self->actions = add(panel, row());
    auto *cancel = add(bar, button("Cancel", [window] { gtk_window_destroy(window); }));
    add(bar, expand(label("")));
    auto *action = add(bar, styled(button(saving ? "Save result" : "Delete result",
                                          [self, cwd, record] { self->submit(cwd, record); }),
                                   saving ? "suggested-action" : "destructive-action"));
    gtk_widget_set_sensitive(action, error.empty());
    // Once submitted, the atomic write cannot be cancelled. Keep the
    // confirmation open to deliver either its timestamp or the error.
    g_signal_connect(window, "close-request", G_CALLBACK(+[](GtkWindow *, gpointer data) -> gboolean {
                         return static_cast<Prompt *>(data)->busy;
                     }),
                     self.get());
    auto *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed",
                     G_CALLBACK(+[](GtkEventControllerKey *, guint key, guint, GdkModifierType,
                                    gpointer data) -> gboolean {
                         return key == GDK_KEY_Escape && static_cast<Prompt *>(data)->busy;
                     }),
                     self.get());
    gtk_widget_add_controller(GTK_WIDGET(window), keys);
    connect(GTK_WIDGET(window), "unmap", [self] {
        self->closed = true;
        self->done = {};
    });
    gtk_window_present(window);
    gtk_widget_grab_focus(cancel);
}

// Saved paths only identify expected values. A workspace to inspect comes
// exclusively from the current directory or a validated retained worktree.
struct Catalog {
    vector<Record> rows;
    vector<task_tree::Plan> trees;
    task_diff::Snapshot current;
    string error, tree_error;
    optional<task_review::Workspace> workspace(const string &cwd, const Record &r) const {
        if (r.base.empty() || r.root.empty())
            return nullopt;
        if (!r.isolated) {
            if (r.root != current.root || current.head.empty() || !r.branch.empty() || !r.path.empty())
                return nullopt;
            return task_review::Workspace{cwd, current.root, r.base, nullopt};
        }
        for (const auto &plan : trees)
            if (plan.branch == r.branch && plan.base == r.base && plan.path == r.path && plan.root == r.root)
                return task_review::Workspace{plan.cwd, plan.path, plan.base, plan};
        return nullopt;
    }
};

Catalog read_history(const string &cwd, const string &identity) {
    Catalog data;
    try {
        if (directory_id(cwd) != identity)
            throw runtime_error("The task directory changed. Reopen task history.");
        data.rows = task_history::list(cwd);
        bool local = false, isolated = false;
        for (const auto &r : data.rows) {
            if (r.directory_id != identity)
                throw runtime_error("These task results belong to another directory.");
            if (r.base.empty())
                continue;
            if (r.isolated)
                isolated = true;
            else
                local = true;
        }
        if (local)
            data.current = task_diff::baseline(cwd);
        if (isolated) {
            try {
                data.trees = task_tree::retained(cwd);
            } catch (const exception &e) {
                data.tree_error = e.what();
            }
        }
        if (directory_id(cwd) != identity)
            throw runtime_error("The task directory changed. Reopen task history.");
    } catch (const exception &e) {
        data = {};
        data.error = e.what();
    }
    return data;
}

struct Browser : enable_shared_from_this<Browser> {
    GtkWindow *window{};
    GtkWidget *rows{}, *refresh{}, *status{};
    string cwd, identity;
    unsigned revision = 0;
    bool busy = false, closed = false;

    void load(optional<Record> selected = nullopt) {
        if (closed || busy || identity.empty())
            return;
        busy = true;
        gtk_widget_set_sensitive(refresh, false);
        gtk_widget_set_sensitive(rows, false);
        gtk_label_set_text(GTK_LABEL(status), selected ? "Checking this result…" : "Reading local results…");
        local::background<Catalog>(
            GTK_WIDGET(window), [cwd = cwd, id = identity] { return read_history(cwd, id); },
            [weak = weak_from_this(), selected](Catalog data) {
                auto self = weak.lock();
                if (!self || self->closed)
                    return;
                self->busy = false;
                gtk_widget_set_sensitive(self->refresh, true);
                gtk_widget_set_sensitive(self->rows, true);
                if (selected && data.error.empty()) {
                    const auto &r = *selected;
                    bool found = ranges::find(data.rows, r) != data.rows.end();
                    if (auto workspace = data.workspace(self->cwd, r); found && workspace) {
                        gtk_label_set_text(GTK_LABEL(self->status), "Saved results are read only.");
                        task_review::changes(
                            self->window, r.name, std::move(*workspace),
                            {r.check, r.fingerprint, r.changed, task_review::Decision::None, r.accepted});
                        return;
                    }
                    if (!found)
                        data.error = "This result was changed or deleted. The list has been refreshed.";
                }
                self->render(data);
            });
    }

    void render(const Catalog &data) {
        ++revision;
        clear(rows);
        string message =
            !data.error.empty() ? data.error
            : data.rows.empty()
                ? "No saved results for this directory."
                : "Saved results are read only. Select Changes to compare current files with the saved base.";
        gtk_label_set_text(GTK_LABEL(status), message.c_str());
        for (const auto &r : data.rows) {
            auto *card = add(rows, styled(column(5), "card"));
            auto *bar = add(card, row());
            auto *name = add(bar, expand(label(r.name, "heading")));
            gtk_widget_set_tooltip_text(name, r.name.c_str());
            bool available = data.workspace(cwd, r).has_value();
            if (available) {
                add(bar, button("Changes", [weak = weak_from_this(), r, version = revision] {
                        if (auto self = weak.lock(); self && !self->closed && self->revision == version)
                            self->load(r);
                    }));
            }
            add(bar, button("Delete", [weak = weak_from_this(), r, version = revision] {
                    auto self = weak.lock();
                    if (!self || self->closed || self->busy || self->revision != version)
                        return;
                    prompt(
                        self->window, self->cwd, r,
                        [weak](const Record &) {
                            if (auto self = weak.lock())
                                self->load();
                        },
                        false);
                }));
            paragraph(card, outcome(r), "caption");
            paragraph(card, timestamp(r.saved) +
                                (r.isolated ? "   ·   Separate worktree" : "   ·   Current directory"));
            if (!r.base.empty() && !available) {
                auto error = r.isolated ? data.tree_error : data.current.notice;
                if (error.empty())
                    error = r.isolated ? "No matching retained worktree." : "The repository has changed.";
                paragraph(card, "Changes unavailable. " + error, "bad");
            }
            auto *more = add(card, gtk_expander_new("Saved details"));
            auto *text = label(details(r), "monospace");
            gtk_label_set_wrap(GTK_LABEL(text), true);
            gtk_label_set_wrap_mode(GTK_LABEL(text), PANGO_WRAP_CHAR);
            gtk_label_set_ellipsize(GTK_LABEL(text), PANGO_ELLIPSIZE_NONE);
            gtk_label_set_selectable(GTK_LABEL(text), true);
            gtk_expander_set_child(GTK_EXPANDER(more), text);
        }
    }
};
} // namespace

void confirm(GtkWindow *parent, const string &cwd, Record record, Stored stored) {
    prompt(parent, cwd, std::move(record), std::move(stored), true);
}

void browser(GtkWindow *parent, const string &cwd) {
    auto self = make_shared<Browser>();
    self->cwd = cwd;
    auto *panel = pad(column(10), 16);
    auto *window = self->window = dialog(parent, "Task history", 790, 560, panel);
    auto *bar = add(panel, row());
    add(bar, expand(label("Task history", "title")));
    self->refresh = add(bar, button("Refresh", [self] { self->load(); }));
    auto *path = add(panel, label(cwd, "monospace"));
    gtk_widget_set_tooltip_text(path, cwd.c_str());
    self->status = paragraph(panel, "");
    self->rows = column(8);
    add(panel, scroll(self->rows));
    auto *foot = add(panel, row());
    add(foot, expand(label("Deleting a result keeps the worktree and branch.", "caption")));
    add(foot, button("Close", [window] { gtk_window_destroy(window); }));
    connect(GTK_WIDGET(window), "unmap", [self] { self->closed = true; });
    gtk_window_present(window);
    try {
        self->identity = directory_id(cwd);
        self->load();
    } catch (const exception &e) {
        gtk_label_set_text(GTK_LABEL(self->status), e.what());
        gtk_widget_set_sensitive(self->refresh, false);
    }
}
} // namespace temper::task_history
