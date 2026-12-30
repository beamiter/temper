#include "excerpt_git_ui.hpp"
#include "diff_view.hpp"
#include "excerpt_git.hpp"
#include "file_access.hpp"

#include <exception>
#include <memory>

namespace temper::excerpt {
namespace {
using namespace ui;
using namespace std;

void caption(GtkWidget *item, const string &text) {
    gtk_label_set_text(GTK_LABEL(item), text.c_str());
    gtk_widget_set_tooltip_text(item, text.empty() ? nullptr : text.c_str());
}

struct Review : enable_shared_from_this<Review> {
    string path;
    GtkWidget *panel, *head, *summary, *status, *lines, *diff;
    GtkTextView *view;
    GtkTextBuffer *buffer;
    bool blaming = false, busy = false;
    unsigned revision = 0;

    void render(const Comparison &file) {
        const auto &detail = file.detail;
        if (file.head.empty()) {
            caption(head, "HEAD unavailable");
            caption(summary, "");
            styled(status, "bad");
            caption(status, detail.notice);
            return;
        }
        caption(head, "HEAD  " + file.head);
        if (blaming) {
            caption(summary, "Committed lines at HEAD");
            display_blame(buffer, detail.text);
        } else {
            string stats = "HEAD to working file";
            if (detail.files)
                stats += "    +" + to_string(detail.added) + "    −" + to_string(detail.removed);
            caption(summary, stats);
            display_diff(buffer, detail.text);
        }
        GtkTextIter first;
        gtk_text_buffer_get_start_iter(buffer, &first);
        gtk_text_buffer_place_cursor(buffer, &first);
        gtk_text_view_scroll_to_mark(view, gtk_text_buffer_get_insert(buffer), 0, true, 0, 0);
        string message = detail.notice;
        if (message.empty())
            message = blaming ? "First-parent history at HEAD. Uncommitted edits are excluded."
                              : "Includes staged and unstaged changes in this file.";
        caption(status, message);
    }

    // One read at a time. Rapid switches retain only the newest request.
    void start() {
        busy = true;
        local::background<Comparison>(
            panel,
            [absolute = path, mode = blaming] {
                try {
                    return compare(absolute, mode);
                } catch (const exception &e) {
                    Comparison error;
                    error.detail.notice = e.what();
                    return error;
                }
            },
            [weak = weak_from_this(), stamp = revision](Comparison value) {
                auto self = weak.lock();
                if (!self || !gtk_widget_get_root(self->panel))
                    return;
                if (self->revision != stamp)
                    return self->start();
                self->busy = false;
                self->render(value);
            });
    }

    void refresh(bool mode) {
        ++revision;
        blaming = mode;
        gtk_widget_remove_css_class(mode ? diff : lines, "tab-active");
        styled(mode ? lines : diff, "tab-active");
        gtk_widget_remove_css_class(status, "bad");
        caption(head, "Reading HEAD…");
        caption(summary, mode ? "Reading line origins…" : "Comparing file…");
        caption(status, "");
        gtk_text_buffer_set_text(buffer, "", 0);
        if (!busy)
            start();
    }
};
} // namespace

void review_git(GtkWindow *parent, const string &absolute, bool blame) {
    if (!parent || !local::valid_path(absolute))
        return;
    auto state = make_shared<Review>();
    state->path = absolute;
    auto *panel = state->panel = pad(column(10), 14);
    auto *window = dialog(parent, "Git file review", 900, 570, panel);
    auto *top = add(panel, row(10));
    add(top, label("Git", "accent"));
    auto *file = add(top, expand(label(absolute, "monospace")));
    gtk_label_set_selectable(GTK_LABEL(file), true);
    gtk_label_set_ellipsize(GTK_LABEL(file), PANGO_ELLIPSIZE_MIDDLE);
    gtk_widget_set_tooltip_text(file, absolute.c_str());
    add(top, label("Read only", "caption"));
    add(top, button("Refresh", [state] { state->refresh(state->blaming); }, "Reread HEAD and file (F5)"));
    state->head = add(panel, label("", "monospace"));
    gtk_label_set_selectable(GTK_LABEL(state->head), true);
    auto *modes = add(panel, row(8));
    state->lines = add(modes, button(
                                  "Blame", [state] { state->refresh(true); },
                                  "Find the author and commit for each line at HEAD"));
    state->diff = add(modes, button(
                                 "Diff vs HEAD", [state] { state->refresh(false); },
                                 "Compare the working file with the version at HEAD"));
    state->summary = add(modes, expand(label("", "caption")));
    state->view = diff_view(panel);
    state->buffer = gtk_text_view_get_buffer(state->view);
    state->status = add(panel, label("", "caption"));
    auto *keys = gtk_event_controller_key_new();
    g_signal_connect(keys, "key-pressed",
                     G_CALLBACK(+[](GtkEventControllerKey *, guint key, guint, GdkModifierType mods,
                                    gpointer data) -> gboolean {
                         if (key != GDK_KEY_F5 || (mods & gtk_accelerator_get_default_mod_mask()))
                             return false;
                         auto *self = static_cast<Review *>(data);
                         self->refresh(self->blaming);
                         return true;
                     }),
                     state.get());
    gtk_widget_add_controller(panel, keys);
    state->refresh(blame);
    gtk_window_present(window);
}
} // namespace temper::excerpt
