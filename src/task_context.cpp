#include "task_context.hpp"
#include "ui.hpp"
#include <limits>

namespace temper::task_context {
namespace {
using namespace std;
using namespace ui;
using namespace materials;

// Write edits through immediately so that Escape and the window close button
// preserve even an unfinished or over-budget draft.
GtkWidget *editor(GtkWidget *box, const char *title, const string &text, bool source,
                  function<void(string)> change) {
    auto *field = gtk_text_view_new();
    auto *view = GTK_TEXT_VIEW(field);
    gtk_accessible_update_property(GTK_ACCESSIBLE(view), GTK_ACCESSIBLE_PROPERTY_LABEL, title, -1);
    gtk_text_view_set_monospace(view, source);
    gtk_text_view_set_wrap_mode(view, GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin(view, 10);
    gtk_text_view_set_right_margin(view, 10);
    gtk_text_view_set_top_margin(view, 8);
    gtk_text_view_set_bottom_margin(view, 8);
    auto *frame = add(box, scroll(field));
    gtk_scrolled_window_set_has_frame(GTK_SCROLLED_WINDOW(frame), true);
    gtk_widget_set_vexpand(frame, false);
    gtk_widget_set_size_request(frame, -1, source ? 128 : 76);
    auto *buffer = gtk_text_view_get_buffer(view);
    gtk_text_buffer_set_text(buffer, text.c_str(), -1);
    using Update = function<void(string)>;
    g_signal_connect_data(
        buffer, "changed", G_CALLBACK(+[](GtkTextBuffer *buffer, gpointer p) {
            GtkTextIter a;
            GtkTextIter b;
            gtk_text_buffer_get_bounds(buffer, &a, &b);
            (*static_cast<Update *>(p))(take(gtk_text_buffer_get_text(buffer, &a, &b, true)));
        }),
        new Update(std::move(change)), [](gpointer p, GClosure *) { delete static_cast<Update *>(p); },
        G_CONNECT_DEFAULT);
    return field;
}

struct Panel : enable_shared_from_this<Panel> {
    shared_ptr<Packet> draft;
    Transfer transfer;
    GtkWindow *window{};
    GtkWidget *summary{}, *status{}, *list{}, *append{}, *send{};
    unsigned generation = 0;
    bool closed = false, copying = false;

    void say(const string &message) { gtk_label_set_text(GTK_LABEL(status), message.c_str()); }

    bool update() {
        auto count = draft->items.size(), bytes = draft->bytes();
        string info =
            to_string(count) + " / 16 materials   ·   " + to_string(bytes) + " / 65,536 UTF-8 bytes";
        gtk_label_set_text(GTK_LABEL(summary), info.c_str());
        gtk_widget_set_sensitive(append, count < max_items);
        string reason;
        if (count > max_items)
            reason = "Remove materials to stay within the 16-item limit.";
        else if (bytes > max_bytes)
            reason = "Over budget by " + to_string(bytes - max_bytes) + " bytes. Shorten or remove text.";
        else if (send) {
            try {
                draft->encode();
            } catch (const exception &e) {
                reason = e.what();
            }
        }
        if (send)
            gtk_widget_set_sensitive(send, !copying && reason.empty());
        say(reason);
        return reason.empty();
    }

    void changed() {
        if (draft->revision == numeric_limits<int64_t>::max()) {
            draft->revision = 1;
            draft->conversation = "temper-" + take(g_uuid_string_random());
        } else
            ++draft->revision;
        update();
    }

    void copy_draft() {
        if (closed || copying || !transfer || !update())
            return;
        copying = true;
        gtk_widget_set_sensitive(send, false);
        auto callback = transfer;
        bool ok = false;
        try {
            ok = callback(window, *draft);
        } catch (const exception &) {
            // The original packet is still owned by the local task.
        }
        copying = false;
        if (!closed && update())
            say(ok ? "Copied to a new Eva materials draft. Nothing was sent."
                   : "Could not open Eva materials. Your local draft is unchanged.");
    }

    void rebuild(bool focus = false) {
        auto stamp = ++generation;
        clear(list);
        if (draft->items.empty())
            add(list, label("Add a note, or capture a diff or log from the task.", "muted"));
        for (size_t i = 0; i < draft->items.size(); ++i) {
            const auto &item = draft->items[i];
            auto *card = add(list, column());
            auto *bar = add(card, row());
            add(bar, label(item.display_kind(), item.truncated ? "accent" : "heading"));
            auto *name = add(bar, expand(gtk_entry_new()));
            gtk_entry_set_placeholder_text(GTK_ENTRY(name), "Material label");
            gtk_editable_set_text(GTK_EDITABLE(name), item.label.c_str());
            // A text buffer can outlive its row after a removal.
            auto valid = [self = shared_from_this(), stamp, i] {
                return !self->closed && stamp == self->generation && i < self->draft->items.size();
            };
            connect(name, "changed", [this, valid, i, name] {
                if (!valid())
                    return;
                draft->items[i].label = gtk_editable_get_text(GTK_EDITABLE(name));
                changed();
            });
            add(bar, button("Remove", [this, valid, i] {
                    if (!valid())
                        return;
                    draft->items.erase(draft->items.begin() + i);
                    rebuild();
                    changed();
                }));
            auto *field = editor(card, "Material text", item.text, true, [this, valid, i](string value) {
                if (!valid())
                    return;
                draft->items[i].text = std::move(value);
                changed();
            });
            if (focus && i + 1 == draft->items.size())
                gtk_widget_grab_focus(field);
        }
    }

    void present(GtkWindow *parent, const string &name) {
        auto self = shared_from_this();
        auto *box = pad(column(10), 16);
        window = dialog(parent, "Task context", 780, 660, box);
        add(box, label(name, "title"));
        add(box, label("Local to this task until the queue closes. Nothing is saved or sent automatically.",
                       "caption"));
        constexpr array titles{"Goal", "Completed", "Remaining", "Constraints"};
        GtkWidget *line{};
        for (size_t i = 0; i < titles.size(); ++i) {
            if (i % 2 == 0) {
                line = add(box, row(12));
                gtk_box_set_homogeneous(GTK_BOX(line), true);
            }
            auto *cell = add(line, expand(column(4)));
            add(cell, label(titles[i], "heading"));
            editor(cell, titles[i], draft->notes[i], false, [self, i](string text) {
                if (self->closed)
                    return;
                self->draft->notes[i] = std::move(text);
                self->changed();
            });
        }
        auto *bar = add(box, row());
        summary = add(bar, expand(label("", "caption")));
        append = add(bar, button("Add note", [self] {
                         if (self->closed || self->draft->items.size() >= max_items)
                             return;
                         self->draft->items.push_back({"Note", "Note", ""});
                         self->rebuild(true);
                         self->changed();
                     }));
        list = column(14);
        add(box, scroll(list));
        status = add(box, label("", "muted"));
        gtk_label_set_wrap(GTK_LABEL(status), true);
        gtk_label_set_ellipsize(GTK_LABEL(status), PANGO_ELLIPSIZE_NONE);
        auto *buttons = add(box, row());
        add(buttons, button("Close", [self] {
                if (!self->closed)
                    gtk_window_destroy(self->window);
            }));
        add(buttons, expand(label("")));
        if (transfer)
            send = add(buttons, styled(button("Copy to Eva materials", [self] { self->copy_draft(); }),
                                       "suggested-action"));
        connect(GTK_WIDGET(window), "unmap", [self] {
            self->closed = true;
            self->transfer = {};
        });
        rebuild();
        update();
        gtk_window_present(window);
    }
};
} // namespace

void show(GtkWindow *parent, const string &name, shared_ptr<Packet> draft, Transfer transfer) {
    if (!draft)
        return;
    auto panel = make_shared<Panel>();
    panel->draft = std::move(draft);
    panel->transfer = std::move(transfer);
    panel->present(parent, name);
}
} // namespace temper::task_context
