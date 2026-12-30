#include "task_context.hpp"
#include <cassert>
#include <string_view>

namespace {
using namespace std;
using namespace temper;

GtkWidget *dialog(GtkWindow *parent) {
    auto *windows = gtk_window_get_toplevels();
    for (guint i = 0; i < g_list_model_get_n_items(windows); ++i) {
        g_autoptr(GtkWindow) w = GTK_WINDOW(g_list_model_get_item(windows, i));
        if (gtk_window_get_transient_for(w) == parent && !g_strcmp0(gtk_window_get_title(w), "Task context"))
            return GTK_WIDGET(w);
    }
    return nullptr;
}

GtkWidget *lookup(GtkWidget *w, GType type, string_view text = {}, size_t *skip = nullptr) {
    if (g_type_is_a(G_OBJECT_TYPE(w), type)) {
        if (skip && *skip)
            --*skip;
        else if (text.empty() ||
                 (GTK_IS_BUTTON(w) && gtk_button_get_label(GTK_BUTTON(w)) &&
                  text == gtk_button_get_label(GTK_BUTTON(w))) ||
                 (GTK_IS_LABEL(w) &&
                  string_view(gtk_label_get_text(GTK_LABEL(w))).find(text) != string_view::npos))
            return w;
    }
    for (auto *child = gtk_widget_get_first_child(w); child; child = gtk_widget_get_next_sibling(child))
        if (auto *result = lookup(child, type, text, skip))
            return result;
    return nullptr;
}

GtkTextBuffer *field(GtkWidget *dialog, size_t index) {
    auto *view = lookup(dialog, GTK_TYPE_TEXT_VIEW, {}, &index);
    assert(view && gtk_text_view_get_editable(GTK_TEXT_VIEW(view)));
    return gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
}

void click(GtkWidget *dialog, const char *name) {
    auto *button = lookup(dialog, GTK_TYPE_BUTTON, name);
    assert(button && gtk_widget_is_sensitive(button));
    g_signal_emit_by_name(button, "clicked");
}

constexpr auto copy_label = "Copy to Eva materials";

void local(GtkWindow *parent) {
    auto draft = make_shared<materials::Packet>();
    draft->items = {{"Diff", "Changes", "-1\n+2", true}, {"Log", "Build", "Done"}};
    task_context::show(parent, "Adjust size", draft);
    auto *w = dialog(parent);
    assert(w && !lookup(w, GTK_TYPE_BUTTON, copy_label));
    assert(lookup(w, GTK_TYPE_LABEL, "Partial") && lookup(w, GTK_TYPE_LABEL, "2 / 16"));
    for (size_t i = 0; i < 4; ++i)
        gtk_text_buffer_set_text(field(w, i), materials::fields[i], -1);
    auto *label = lookup(w, GTK_TYPE_ENTRY);
    gtk_editable_set_text(GTK_EDITABLE(label), "Updated");
    gtk_text_buffer_set_text(field(w, 4), "Edited excerpt", -1);
    assert(draft->items.front() == (materials::Item{"Diff", "Updated", "Edited excerpt", true}));
    for (size_t i = 0; i < 4; ++i)
        assert(draft->notes[i] == materials::fields[i]);
    click(w, "Close");
    assert(!dialog(parent));
    auto saved = *draft;
    auto other = make_shared<materials::Packet>();
    task_context::show(parent, "Another task", other);
    auto *next = dialog(parent);
    assert(gtk_text_buffer_get_char_count(field(next, 0)) == 0 && !lookup(next, GTK_TYPE_ENTRY));
    click(next, "Add note");
    gtk_text_buffer_set_text(field(next, 4), "Local only", -1);
    gtk_window_destroy(GTK_WINDOW(next));
    assert(*draft == saved && other->items.front().text == "Local only");
    task_context::show(parent, "Adjust size", draft);
    w = dialog(parent);
    assert(gtk_text_buffer_get_char_count(field(w, 4)) == 14 && *draft == saved);
    g_autoptr(GtkTextBuffer) stale = GTK_TEXT_BUFFER(g_object_ref(field(w, 4)));
    click(w, "Remove");
    gtk_text_buffer_set_text(stale, "Stale edit", -1);
    assert(draft->items.size() == 1 && draft->items.front().text == "Done");
    gtk_window_destroy(GTK_WINDOW(w));
}

void transfers(GtkWindow *parent) {
    auto draft = make_shared<materials::Packet>();
    draft->project = "project";
    draft->conversation = "task";
    draft->items = {{"Log", "Check", string(materials::max_bytes, 'a'), true}};
    int calls = 0;
    materials::Packet copied;
    task_context::show(parent, "Run check", draft, [&](GtkWindow *editor, const materials::Packet &packet) {
        assert(GTK_WIDGET(editor) == dialog(parent) && &packet == draft.get());
        if (++calls == 1)
            return false;
        copied = packet;
        return true;
    });
    auto *w = dialog(parent);
    auto *copy = lookup(w, GTK_TYPE_BUTTON, copy_label);
    assert(copy && !gtk_widget_is_sensitive(copy) && lookup(w, GTK_TYPE_LABEL, "Over budget"));
    g_signal_emit_by_name(copy, "clicked");
    assert(calls == 0 && draft->items.front().text.size() == materials::max_bytes);
    gtk_text_buffer_set_text(field(w, 4), "中文", -1);
    assert(lookup(w, GTK_TYPE_LABEL, "11 / 65,536") && gtk_widget_is_sensitive(copy));
    gtk_text_buffer_set_text(field(w, 0), "\x01", -1);
    assert(!gtk_widget_is_sensitive(copy));
    gtk_text_buffer_set_text(field(w, 0), "Inspect this", -1);
    auto before = *draft;
    click(w, copy_label);
    assert(calls == 1 && *draft == before && lookup(w, GTK_TYPE_LABEL, "Could not open"));
    click(w, copy_label);
    assert(calls == 2 && copied == before && copied.items.front().truncated);
    gtk_text_buffer_set_text(field(w, 0), "Keep editing", -1);
    assert(copied == before && *draft != before);
    click(w, "Close");
    assert(calls == 2);

    draft->items.assign(materials::max_items, {"Note", "A", "B"});
    task_context::show(parent, "Full", draft);
    w = dialog(parent);
    auto *add = lookup(w, GTK_TYPE_BUTTON, "Add note");
    assert(!gtk_widget_is_sensitive(add));
    g_signal_emit_by_name(add, "clicked");
    assert(draft->items.size() == materials::max_items);
    click(w, "Remove");
    assert(gtk_widget_is_sensitive(add));
    click(w, "Close");

    // A host callback can synchronously close the originating window.
    task_context::show(parent, "Close during copy", draft, [](GtkWindow *editor, const materials::Packet &) {
        gtk_window_destroy(editor);
        return false;
    });
    click(dialog(parent), copy_label);
    assert(!dialog(parent));
}
} // namespace

int main() {
    gtk_init();
    auto *parent = GTK_WINDOW(gtk_window_new());
    gtk_window_present(parent);
    local(parent);
    transfers(parent);
    gtk_window_destroy(parent);
}
