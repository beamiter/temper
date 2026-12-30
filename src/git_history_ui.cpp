#include "diff_view.hpp"
#include "file_access.hpp"
#include "git_history.hpp"
#include <algorithm>

namespace temper::git_history {
namespace {
using namespace std;
using namespace ui;

void caption(GtkWidget *label, const string &text) {
    gtk_label_set_text(GTK_LABEL(label), text.c_str());
    gtk_widget_set_tooltip_text(label, text.empty() ? nullptr : text.c_str());
}

string input(GtkWidget *entry) {
    return gtk_editable_get_text(GTK_EDITABLE(entry));
}

enum class Read { None, Log, Patch, Blame };

struct Browser : enable_shared_from_this<Browser> {
    GtkWidget *panel, *repo, *query, *file, *list, *count, *notice;
    GtkWidget *title, *meta, *copy_id, *patch_button, *blame_button, *summary, *status;
    GtkTextView *view;
    GtkTextBuffer *buffer;
    string cwd, search, path, selected, restore;
    History history;
    bool busy = false, blaming = false;
    Read pending = Read::None;
    unsigned revision = 0;

    void controls() {
        bool chosen = !selected.empty();
        gtk_widget_set_sensitive(copy_id, chosen);
        gtk_widget_set_sensitive(patch_button, chosen);
        gtk_widget_set_sensitive(blame_button, chosen && !input(file).empty());
    }

    void clear_detail(const string &message) {
        gtk_text_buffer_set_text(buffer, "", 0);
        caption(summary, message);
        caption(status, "");
        for (auto *button : {patch_button, blame_button})
            gtk_widget_remove_css_class(button, "tab-active");
        controls();
    }

    void display_blame(const string &text) {
        // Retain the full ids in the buffer but leave room for the source.
        // Only the numeric line and the fixed-width id form the prefix.
        auto rows = std::count(text.begin(), text.end(), '\n');
        string aligned;
        const int width = int(to_string(rows).size());
        int line = 0;
        for (size_t start = 0; start < text.size();) {
            auto end = text.find('\n', start);
            if (end == string::npos)
                break;
            aligned.append(width - to_string(++line).size(), ' ');
            aligned.append(text, start, end + 1 - start);
            start = end + 1;
        }
        gtk_text_buffer_set_text(buffer, aligned.data(), aligned.size());
        GtkTextIter at;
        gtk_text_buffer_get_start_iter(buffer, &at);
        while (!gtk_text_iter_is_end(&at)) {
            auto begin = at;
            gtk_text_iter_forward_chars(&at, width + 2);
            gtk_text_buffer_apply_tag_by_name(buffer, "number", &begin, &at);
            begin = at;
            gtk_text_iter_forward_chars(&at, 10);
            gtk_text_buffer_apply_tag_by_name(buffer, "commit", &begin, &at);
            begin = at;
            gtk_text_iter_forward_chars(&at, 30);
            gtk_text_buffer_apply_tag_by_name(buffer, "suffix", &begin, &at);
            gtk_text_iter_forward_line(&at);
        }
    }

    void display(Detail result) {
        if (blaming) {
            display_blame(result.text);
            caption(summary, "Line origins at " + selected.substr(0, 10));
        } else {
            display_diff(buffer, result.text);
            string stats = to_string(result.files) + (result.files == 1 ? " file" : " files") + "    +" +
                           to_string(result.added) + "    −" + to_string(result.removed);
            caption(summary, result.text.empty() ? "" : stats);
        }
        GtkTextIter start;
        gtk_text_buffer_get_start_iter(buffer, &start);
        gtk_text_buffer_place_cursor(buffer, &start);
        gtk_text_view_scroll_to_mark(view, gtk_text_buffer_get_insert(buffer), 0, true, 0, 0);
        if (result.notice.empty()) {
            if (result.text.empty())
                result.notice = blaming ? "No lines in this file." : "No changes for this selection.";
            else
                result.notice = blaming
                                    ? "Blame shows the last change to each line."
                                    : "Compared with the first parent, or an empty tree for a root commit.";
        }
        caption(status, result.notice);
    }

    void preview(bool lines) {
        if (selected.empty() || (lines && input(file).empty()))
            return;
        blaming = lines;
        clear_detail(lines ? "Reading line origins…" : "Reading patch…");
        styled(lines ? blame_button : patch_button, "tab-active");
        request(lines ? Read::Blame : Read::Patch);
    }

    // A file can be inspected at any selected commit, even one that did not
    // modify it. Only Search, Enter or Refresh filters the list by that file.
    void file_changed() {
        if (selected.empty())
            return;
        request(Read::None);
        clear_detail("Choose a view for this commit");
        caption(status, "Patch and Blame use the file above. Search updates the commit list.");
    }

    void choose() {
        auto *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(list));
        if (!row || !gtk_widget_get_root(panel))
            return;
        auto index = size_t(gtk_list_box_row_get_index(row));
        if (index >= history.items.size())
            return;
        const auto &commit = history.items[index];
        selected = commit.id;
        caption(title, commit.summary);
        caption(meta, selected.substr(0, 12) + "    ·    " + commit.author + "    ·    " + commit.date);
        gtk_widget_set_tooltip_text(copy_id, ("Copy commit ID\n" + selected).c_str());
        preview(blaming && !input(file).empty());
    }

    void display(History result) {
        history = std::move(result);
        auto &items = history.items;
        caption(repo, history.root.empty() ? cwd : history.root);
        string scope = to_string(items.size()) + (items.size() == 1 ? " commit" : " commits");
        if (!path.empty())
            scope += "   ·   " + path;
        caption(count, scope);
        string hint = history.notice;
        if (history.capped)
            hint = hint.empty() ? "Limited results. Narrow your search." : "Limited results   ·   " + hint;
        if (hint.empty())
            hint = items.empty() ? "No matching commits. Try a different search or file."
                                 : "HEAD " + history.head.substr(0, 12) + "    ·    Enter to apply filters";
        caption(notice, hint);
        if (items.empty()) {
            caption(title, history.capped           ? "No matches within the search limit"
                           : history.notice.empty() ? "No matching commits"
                                                    : "History unavailable");
            return;
        }
        int preferred = 0;
        auto *box = GTK_LIST_BOX(list);
        for (size_t i = 0; i < items.size(); ++i) {
            auto &commit = items[i];
            if (commit.id == restore)
                preferred = int(i);
            auto *item = pad(column(3), 7);
            add(item, label(commit.summary));
            auto *line = add(item, row(8));
            add(line, label(commit.id.substr(0, 8), "monospace"));
            add(line, expand(label(commit.author, "caption")));
            add(line, label(commit.date.substr(0, 10), "caption"));
            auto tip = commit.summary + "\n" + commit.id + "\n" + commit.author + "    " + commit.date;
            gtk_widget_set_tooltip_text(item, tip.c_str());
            gtk_list_box_append(box, item);
        }
        auto *target = gtk_list_box_get_row_at_index(box, preferred);
        gtk_list_box_select_row(box, target);
        if (preferred > 0)
            gtk_widget_grab_focus(GTK_WIDGET(target));
    }

    // Serialize disk reads. A superseded result never replaces a newer
    // selection, and a worker keeps neither the dialog nor the browser alive.
    void start() {
        if (busy || pending == Read::None)
            return;
        auto next = exchange(pending, Read::None);
        busy = true;
        auto done = [weak = weak_from_this(), stamp = revision](auto result) {
            auto self = weak.lock();
            if (!self || !gtk_widget_get_root(self->panel))
                return;
            self->busy = false;
            if (self->revision == stamp)
                self->display(std::move(result));
            else
                self->start();
        };
        if (next == Read::Log)
            local::background<History>(
                panel, [cwd = cwd, search = search, path = path] { return log(cwd, search, path); }, done);
        else
            local::background<Detail>(
                panel,
                [root = history.root, id = selected, path = input(file), next] {
                    return next == Read::Blame ? blame(root, id, path) : patch(root, id, path);
                },
                done);
    }

    void request(Read next) {
        ++revision;
        pending = next;
        start();
    }

    void reload() {
        search = input(query);
        path = input(file);
        if (!selected.empty())
            restore = selected;
        selected.clear();
        history = {};
        gtk_list_box_remove_all(GTK_LIST_BOX(list));
        gtk_widget_set_tooltip_text(copy_id, "Copy commit ID");
        caption(title, "");
        caption(meta, "");
        caption(count, "Reading commits…");
        caption(notice, "");
        clear_detail("");
        request(Read::Log);
    }
};

GtkWidget *entry(GtkWidget *bar, const char *hint, const string &initial) {
    auto *field = add(bar, expand(gtk_entry_new()));
    gtk_entry_set_placeholder_text(GTK_ENTRY(field), hint);
    gtk_editable_set_text(GTK_EDITABLE(field), initial.c_str());
    return field;
}
} // namespace

void show(GtkWindow *parent, const std::string &cwd, const std::string &query, const std::string &path) {
    if (!parent || cwd.empty())
        return;
    auto state = make_shared<Browser>();
    state->cwd = cwd;
    auto *panel = state->panel = pad(column(10), 14);
    auto *window = dialog(parent, "Git history", 1000, 640, panel);
    auto *header = add(panel, row(12));
    add(header, label("Git", "accent"));
    state->repo = add(header, expand(label(cwd)));
    add(header, label("Read only", "caption"));
    add(header, button("Refresh", [state] { state->reload(); }, "Refresh Git history (F5)"));

    auto *filters = add(panel, row(8));
    state->query = entry(filters, "Summary, author or commit ID", query);
    state->file = entry(filters, "Repository-relative file (optional)", path);
    gtk_widget_set_tooltip_text(state->query, "Find commits by summary, author or hash (Ctrl+F)");
    gtk_widget_set_tooltip_text(state->file, "One literal path from the repository root (Ctrl+L)");
    add(filters, button("Search", [state] { state->reload(); }, "Apply both filters (Enter)"));

    auto *panes = GTK_PANED(add(panel, expand(gtk_paned_new(GTK_ORIENTATION_HORIZONTAL), true)));
    auto *left = pad(column(), 4);
    gtk_paned_set_start_child(panes, left);
    gtk_paned_set_resize_start_child(panes, false);
    gtk_paned_set_position(panes, 330);
    state->count = add(left, label("", "caption"));
    state->list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(state->list), GTK_SELECTION_BROWSE);
    add(left, scroll(state->list));
    auto *right = pad(column(8), 6);
    gtk_paned_set_end_child(panes, right);
    state->title = add(right, label(""));
    auto *details = add(right, row());
    state->meta = add(details, expand(label("", "caption")));
    state->copy_id = add(details, icon("edit-copy-symbolic", "Copy commit ID", [state] {
                             if (!state->selected.empty())
                                 copy(state->panel, state->selected);
                         }));
    auto *modes = add(right, row(8));
    state->patch_button =
        add(modes,
            button("Patch", [state] { state->preview(false); }, "Compare this commit with its first parent"));
    state->blame_button = add(modes, button(
                                         "Blame", [state] { state->preview(true); },
                                         "Enter a file above to see each line’s author and commit"));
    state->summary = add(modes, expand(label("", "caption")));
    state->view = diff_view(right);
    state->buffer = gtk_text_view_get_buffer(state->view);
    gtk_text_buffer_create_tag(state->buffer, "number", "foreground", "#9caec5", nullptr);
    gtk_text_buffer_create_tag(state->buffer, "commit", "foreground", "#8cc4ff", nullptr);
    gtk_text_buffer_create_tag(state->buffer, "suffix", "invisible", true, nullptr);
    state->status = add(right, label("", "caption"));
    state->notice = add(panel, label("", "caption"));

    connect(state->list, "selected-rows-changed", [state] { state->choose(); });
    connect(state->file, "changed", [state] { state->file_changed(); });
    for (auto *field : {state->query, state->file})
        connect(field, "activate", [state] { state->reload(); });
    auto *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed",
                     G_CALLBACK(+[](GtkEventControllerKey *, guint key, guint, GdkModifierType mods,
                                    gpointer data) -> gboolean {
                         auto *self = static_cast<Browser *>(data);
                         mods = GdkModifierType(mods & gtk_accelerator_get_default_mod_mask());
                         if (key == GDK_KEY_F5 && !mods)
                             self->reload();
                         else if (mods == GDK_CONTROL_MASK && (key == GDK_KEY_f || key == GDK_KEY_l)) {
                             auto *field = key == GDK_KEY_f ? self->query : self->file;
                             gtk_widget_grab_focus(field);
                             gtk_editable_select_region(GTK_EDITABLE(field), 0, -1);
                         } else
                             return false;
                         return true;
                     }),
                     state.get());
    gtk_widget_add_controller(panel, keys);
    state->reload();
    gtk_window_set_focus(window, state->query);
    gtk_window_present(window);
}
} // namespace temper::git_history
