#include "vim_git_ui.hpp"
#include "diff_view.hpp"
#include "file_access.hpp"

namespace temper::vim_git {
namespace {
using namespace std;
using namespace ui;

void caption(GtkWidget *widget, const string &value) {
    gtk_label_set_text(GTK_LABEL(widget), value.c_str());
    gtk_widget_set_tooltip_text(widget, value.empty() ? nullptr : value.c_str());
}

string base_name(const string &oid) {
    return oid.empty() ? "Empty tree" : oid.substr(0, 12);
}

struct Compare : enable_shared_from_this<Compare> {
    GtkWidget *panel, *ref, *filter, *stop, *list, *count, *title, *detail, *status, *prev, *next;
    GtkTextView *view;
    string root;
    Changes result;
    vector<size_t> matches;
    size_t offset = 0;
    static constexpr size_t page = 120;
    shared_ptr<GCancellable> pending;
    bool searching = false, updating = false;

    void cancel() {
        if (pending)
            g_cancellable_cancel(pending.get());
        pending.reset();
        searching = false;
        gtk_widget_set_sensitive(stop, false);
    }

    void request() {
        cancel();
        pending = shared_ptr<GCancellable>(g_cancellable_new(), g_object_unref);
        gtk_widget_set_sensitive(stop, true);
    }

    void show(const string &text, const string &hint) {
        display_diff(gtk_text_view_get_buffer(view), text);
        reset_diff_position(view);
        caption(detail, hint);
    }

    void choose() {
        if (updating || searching || !gtk_widget_get_root(panel))
            return;
        auto *selected = gtk_list_box_get_selected_row(GTK_LIST_BOX(list));
        if (!selected)
            return;
        size_t index = offset + gtk_list_box_row_get_index(selected);
        if (index >= matches.size())
            return;
        const auto &item = result.files[matches[index]];
        caption(title, item.path);
        show("", "Reading file…");
        request();
        local::background<Preview>(
            panel,
            [root = result.root, oid = result.oid, path = item.path, token = pending] {
                return preview(root, oid.empty() ? "HEAD" : oid, path, token.get());
            },
            [weak = weak_from_this(), token = pending](Preview diff) {
                auto self = weak.lock();
                if (!self || self->pending != token)
                    return;
                self->cancel();
                if (self->result.oid.empty() && !diff.oid.empty())
                    return self->show("", "The first commit appeared. Compare again.");
                string info = diff.notice;
                if (info.empty())
                    info = to_string(diff.hunks.size()) + (diff.hunks.size() == 1 ? " hunk" : " hunks");
                self->show(diff.text, info);
            });
    }

    void render(size_t start) {
        if (!searching)
            cancel();
        offset = start;
        updating = true;
        auto *box = GTK_LIST_BOX(list);
        gtk_list_box_remove_all(box);
        show("", "");
        caption(title, "");
        size_t end = min(matches.size(), offset + page);
        for (size_t i = offset; i < end; ++i) {
            const auto &item = result.files[matches[i]];
            auto *line = pad(row(9), 7);
            add(line, label(string(1, item.change), "monospace"));
            auto *path = add(line, expand(label(item.path)));
            gtk_label_set_ellipsize(GTK_LABEL(path), PANGO_ELLIPSIZE_MIDDLE);
            gtk_widget_set_tooltip_text(line, item.path.c_str());
            gtk_list_box_append(box, line);
        }
        gtk_widget_set_sensitive(prev, offset > 0);
        gtk_widget_set_sensitive(next, end < matches.size());
        string range = matches.empty() ? "0" : to_string(offset + 1) + "–" + to_string(end);
        caption(count, range + " of " + to_string(matches.size()) + " files");
        gtk_list_box_select_row(box, gtk_list_box_get_row_at_index(box, 0));
        updating = false;
        choose();
    }

    void filter_paths() {
        auto text = local::fold(gtk_editable_get_text(GTK_EDITABLE(filter)));
        matches.clear();
        for (size_t i = 0; i < result.files.size(); ++i)
            if (text.empty() || local::fold(result.files[i].path).find(text) != string::npos)
                matches.push_back(i);
        render(0);
    }

    void clear() {
        cancel();
        result = {};
        matches.clear();
        render(0);
        caption(status, "Press Enter to compare a local ref with the working files.");
    }

    void reload() {
        clear();
        string revision = gtk_editable_get_text(GTK_EDITABLE(ref));
        if (revision.empty())
            return;
        caption(status, "Comparing working files…");
        request();
        searching = true;
        local::background<Changes>(
            panel, [root = root, revision, token = pending] { return changes(root, revision, token.get()); },
            [weak = weak_from_this(), token = pending](Changes data) {
                auto self = weak.lock();
                if (!self || self->pending != token)
                    return;
                self->cancel();
                string hint;
                if (!data.root.empty()) {
                    hint = base_name(data.oid) + " → Working files";
                    if (data.files.empty() && data.notice.empty())
                        hint += "   ·   No visible changes";
                    if (data.skipped)
                        hint += "   ·   " + to_string(data.skipped) + " skipped";
                }
                if (!data.notice.empty())
                    hint += (hint.empty() ? "" : "   ·   ") + data.notice;
                caption(self->status, hint);
                self->result = std::move(data);
                self->filter_paths();
            });
    }
};
} // namespace

GtkWindow *compare_dialog(GtkWindow *parent, const string &root, const string &ref) {
    auto state = make_shared<Compare>();
    state->root = root;
    auto *box = state->panel = pad(column(10), 16);
    auto *window = dialog(parent, "Compare Git ref", 980, 610, box);
    auto *header = add(box, row(12));
    add(header, label("Git", "accent"));
    add(header, expand(label(root)));
    add(header, label("Read only", "caption"));
    auto *bar = add(box, row(8));
    state->ref = add(bar, expand(gtk_entry_new()));
    gtk_entry_set_placeholder_text(GTK_ENTRY(state->ref), "Branch, tag or full commit ID");
    gtk_editable_set_text(GTK_EDITABLE(state->ref), ref.empty() ? "HEAD" : ref.c_str());
    add(bar, button("Compare", [state] { state->reload(); }));
    state->stop =
        add(bar, button("Stop", [state] {
                bool reading = state->searching;
                state->cancel();
                caption(reading ? state->status : state->detail, "Cancelled. Compare again to refresh.");
            }));
    state->status = add(box, label("", "dim-label"));
    auto *panes = GTK_PANED(add(box, expand(gtk_paned_new(GTK_ORIENTATION_HORIZONTAL), true)));
    auto *left = pad(column(6), 4);
    gtk_paned_set_start_child(panes, left);
    gtk_paned_set_resize_start_child(panes, false);
    gtk_paned_set_position(panes, 310);
    state->filter = add(left, gtk_entry_new());
    gtk_entry_set_placeholder_text(GTK_ENTRY(state->filter), "Filter changed paths");
    state->list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(state->list), GTK_SELECTION_BROWSE);
    add(left, scroll(state->list));
    auto *pages = add(left, row());
    state->count = add(pages, expand(label("", "caption")));
    state->prev = add(pages, icon("go-previous-symbolic", "Previous page", [state] {
                          if (state->offset >= Compare::page)
                              state->render(state->offset - Compare::page);
                      }));
    state->next = add(pages, icon("go-next-symbolic", "Next page", [state] {
                          if (state->offset + Compare::page < state->matches.size())
                              state->render(state->offset + Compare::page);
                      }));
    auto *right = pad(column(8), 6);
    gtk_paned_set_end_child(panes, right);
    state->title = add(right, label("", "heading"));
    state->view = diff_view(right);
    state->detail = add(right, label("", "caption"));
    connect(state->list, "selected-rows-changed", [state] { state->choose(); });
    connect(state->filter, "changed", [state] { state->filter_paths(); });
    connect(state->ref, "activate", [state] { state->reload(); });
    connect(state->ref, "changed", [state] { state->clear(); });
    connect(GTK_WIDGET(window), "unmap", [state] { state->cancel(); });
    state->reload();
    gtk_window_set_focus(window, state->ref);
    gtk_window_present(window);
    return window;
}

void show_hunk(GtkWindow *parent, const string &path, const string &oid, const Hunk &hunk) {
    auto *panel = pad(column(10), 14);
    auto *window = dialog(parent, "Git diff", 810, 480, panel);
    add(panel, label(path + "  ·  Line " + to_string(hunk.line), "heading"));
    add(panel, label(base_name(oid) + " → Working file   ·   Read only", "dim-label"));
    auto *view = diff_view(panel);
    display_diff(gtk_text_view_get_buffer(view), hunk.text);
    add(panel, label("Esc to return to Quick open", "caption"));
    gtk_window_present(window);
}
} // namespace temper::vim_git
