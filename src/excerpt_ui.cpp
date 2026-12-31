#include "excerpt_ui.hpp"
#include "excerpt_git_ui.hpp"
#include "file_access.hpp"
#include "ui.hpp"
#include <algorithm>
#include <deque>
#include <optional>
#include <set>
#include <string_view>

namespace temper::excerpt {
namespace {
using namespace std;
using namespace ui;
constexpr auto store_key = "temper-excerpt-collection";
constexpr auto active_key = "temper-active-excerpts";

struct Actions;
struct Request {
    weak_ptr<Actions> origin;
    char key;
    optional<Segment> region;
    guint64 copy_ticket;
};

// A slow validation must not overwrite a more recent copy, including one
// from another application. Track only an order number, never clipboard data.
guint64 &clipboard_epoch(GtkWidget *view) {
    constexpr auto key = "temper-clipboard-epoch";
    auto *clipboard = gtk_widget_get_clipboard(view);
    auto *epoch = static_cast<guint64 *>(g_object_get_data(G_OBJECT(clipboard), key));
    if (!epoch) {
        epoch = new guint64(0);
        g_object_set_data_full(G_OBJECT(clipboard), key, epoch,
                               [](gpointer p) { delete static_cast<guint64 *>(p); });
        g_signal_connect(clipboard, "changed", G_CALLBACK(+[](GdkClipboard *, guint64 *v) { ++*v; }), epoch);
    }
    return *epoch;
}

// A terminal owns its collection. A source window always addresses the
// terminal it came from, even as the main window switches tabs.
struct Store {
    Collection items;
    deque<Request> requests;
    vector<weak_ptr<Actions>> windows;
    void invalidate();
    unsigned revision = 0;
    bool running = false;
};
struct Active {
    weak_ptr<Store> store;
};

Active *active(GtkWindow *parent) {
    return static_cast<Active *>(g_object_get_data(G_OBJECT(parent), active_key));
}

struct Actions : enable_shared_from_this<Actions> {
    GtkWindow *parent;
    GtkWidget *view, *popup, *title, *list, *control;
    function<string()> path;
    weak_ptr<Store> store;
    Selection selected;
    Report report;
    set<guint> held;

    static void run(GtkWindow *parent, shared_ptr<Store> state) {
        while (!state->running && !state->requests.empty()) {
            auto request = std::move(state->requests.front());
            state->requests.pop_front();
            auto source = request.origin.lock();
            if (!source)
                continue;
            state->running = true;
            auto version = state->revision;
            local::background<Result>(
                GTK_WIDGET(parent),
                [key = request.key, part = std::move(request.region), items = state->items] {
                    try {
                        return apply(items, key, part ? &*part : nullptr);
                    } catch (const exception &e) {
                        return Result{items, e.what(), {}};
                    }
                },
                [parent, version, weak = weak_ptr(state), source = request.origin,
                 ticket = request.copy_ticket](Result result) {
                    auto storage = weak.lock();
                    if (!storage)
                        return;
                    storage->running = false;
                    if (version == storage->revision) {
                        if (auto action = source.lock(); action && gtk_widget_get_mapped(action->view)) {
                            storage->items = std::move(result.items);
                            if (!result.clipboard.empty()) {
                                if (clipboard_epoch(action->view) == ticket)
                                    gdk_clipboard_set_text(gtk_widget_get_clipboard(action->view),
                                                           result.clipboard.c_str());
                                else
                                    result.message = "Skipped copy. The clipboard changed during validation.";
                            }
                            action->report(result.message);
                            action->refresh();
                        }
                    }
                    run(parent, storage);
                });
        }
    }

    shared_ptr<Store> current() const {
        auto state = store.lock();
        if (!state || !active(parent) || active(parent)->store.lock() != state)
            return {};
        return state;
    }

    void perform(char key) {
        // The source toolbar stays hidden until the user approves the file.
        if (!gtk_widget_get_mapped(control))
            return;
        auto state = current();
        if (!state)
            return report("Return to the original non-private pane to use excerpts.");
        if (key == 'b' || key == 'd') {
            review_git(GTK_WINDOW(gtk_widget_get_root(view)), path(), key == 'b');
            return;
        }
        if (state->requests.size() >= 12)
            return report("Wait for the pending excerpt checks.");
        optional<Segment> part;
        if (string_view("ayxr").find(key) != string_view::npos) {
            try {
                part = selected();
            } catch (const exception &e) {
                return report(e.what());
            }
        }
        report("Checking source files…");
        bool copies = string_view("yxrlw012345678").find(key) != string_view::npos;
        auto ticket = copies ? ++clipboard_epoch(view) : 0;
        state->requests.push_back({weak_from_this(), key, std::move(part), ticket});
        run(parent, state);
    }

    void refresh() {
        auto state = current();
        auto count = state ? state->items.size() : 0;
        string heading = state ? "Collected in this pane   " + to_string(count) + " / 8"
                               : "Choose the original, non-private pane";
        gtk_label_set_text(GTK_LABEL(title), heading.c_str());
        while (auto *child = gtk_widget_get_first_child(list))
            gtk_box_remove(GTK_BOX(list), child);
        if (!state)
            return;
        for (size_t i = 0; i < count; ++i) {
            auto &part = state->items[i];
            string text = to_string(i + 1) + "   " + local::fs::path(part.path).filename().string() + ":" +
                          to_string(part.first);
            if (part.last > part.first)
                text += "–" + to_string(part.last);
            auto *item = add(list, button("", [this, i] { choose(char('1' + i)); }));
            gtk_button_set_child(GTK_BUTTON(item), label(text));
            gtk_widget_set_tooltip_text(item, ("Copy without local path\n" + part.path).c_str());
        }
    }

    void choose(char key) {
        gtk_popover_popdown(GTK_POPOVER(popup));
        gtk_widget_grab_focus(view);
        perform(key);
    }

    void build() {
        auto *body = pad(column(7), 6);
        popup = gtk_popover_new();
        gtk_popover_set_child(GTK_POPOVER(popup), body);
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(control), popup);
        add(body, label("Current lines", "heading"));
        auto *selection = add(body, row(5));
        auto command = [this](GtkWidget *area, const string &name, char key) {
            add(area, button(name + "  " + key, [this, key] { choose(key); }));
        };
        command(selection, "Add", 'a');
        command(selection, "Link", 'y');
        command(selection, "Markdown", 'x');
        command(selection, "Code", 'r');
        auto *git = add(body, row(5));
        command(git, "Blame at HEAD", 'b');
        command(git, "Diff vs HEAD", 'd');
        title = add(body, label("", "heading"));
        list = column(3);
        auto *scroller = add(body, scroll(list));
        gtk_widget_set_size_request(scroller, 360, 95);
        add(body, label("Select an item or press 1–8 to copy it without its path.", "caption"));
        auto *copy = add(body, row(5));
        command(copy, "Links", 'l');
        command(copy, "Markdown", 'w');
        command(copy, "Without paths", '0');
        auto *organize = add(body, row(5));
        command(organize, "Check", 'i');
        command(organize, "Relocate", 'n');
        command(organize, "Merge", '9');
        auto *remove = add(body, row(5));
        command(remove, "Remove stale", 'g');
        command(remove, "Remove last", 'u');
        command(remove, "Clear", 'z');
        add(body, label("Links and Markdown include absolute paths.", "caption"));
        connect(popup, "show", [weak = weak_from_this()] {
            if (auto self = weak.lock())
                self->refresh();
        });
        auto *keys = gtk_event_controller_key_new();
        gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
        g_signal_connect(keys, "key-pressed",
                         G_CALLBACK(+[](GtkEventControllerKey *, guint key, guint code, GdkModifierType mods,
                                        Actions *self) -> gboolean {
                             if (key > 127 || !gtk_widget_has_focus(self->view) ||
                                 (mods & gtk_accelerator_get_default_mod_mask()) ||
                                 string_view("bdyxrailwnugz0123456789").find(char(key)) == string_view::npos)
                                 return false;
                             if (self->held.insert(code).second)
                                 self->perform(char(key));
                             return true;
                         }),
                         this);
        g_signal_connect(keys, "key-released",
                         G_CALLBACK(+[](GtkEventControllerKey *, guint, guint code, GdkModifierType,
                                        Actions *self) { self->held.erase(code); }),
                         this);
        auto *focus = gtk_event_controller_focus_new();
        g_signal_connect(focus, "leave",
                         G_CALLBACK(+[](GtkEventControllerFocus *, Actions *self) { self->held.clear(); }),
                         this);
        gtk_widget_add_controller(view, focus);
        gtk_widget_add_controller(view, keys);
    }
};

void Store::invalidate() {
    ++revision;
    requests.clear();
    for (auto &weak : windows) {
        if (auto action = weak.lock(); action && gtk_widget_get_mapped(action->view)) {
            gtk_popover_popdown(GTK_POPOVER(action->popup));
            while (auto *child = gtk_widget_get_first_child(action->list))
                gtk_box_remove(GTK_BOX(action->list), child);
        }
    }
}
} // namespace

void clear(GtkWidget *owner) {
    auto *slot = static_cast<shared_ptr<Store> *>(g_object_get_data(G_OBJECT(owner), store_key));
    if (slot)
        (*slot)->invalidate();
    g_object_set_data(G_OBJECT(owner), store_key, nullptr);
}

void focus(GtkWindow *parent, GtkWidget *owner) {
    auto *context = active(parent);
    if (!context) {
        context = new Active;
        g_object_set_data_full(G_OBJECT(parent), active_key, context,
                               [](gpointer data) { delete static_cast<Active *>(data); });
    }
    shared_ptr<Store> state;
    if (owner) {
        auto *slot = static_cast<shared_ptr<Store> *>(g_object_get_data(G_OBJECT(owner), store_key));
        if (!slot) {
            slot = new shared_ptr<Store>(make_shared<Store>());
            g_object_set_data_full(G_OBJECT(owner), store_key, slot,
                                   [](gpointer data) { delete static_cast<shared_ptr<Store> *>(data); });
        }
        state = *slot;
    }
    auto previous = context->store.lock();
    if (previous && previous != state)
        previous->invalidate();
    context->store = state;
}

GtkWidget *menu(GtkWindow *parent, std::function<std::string()> path, GtkWidget *view, Selection selected,
                Report report) {
    auto actions = make_shared<Actions>();
    // Quick Select can open a preview inside another transient dialog.
    // Reuse the terminal's context, including its private/disabled state.
    while (!active(parent)) {
        auto *host = gtk_window_get_transient_for(parent);
        if (!host)
            break;
        parent = host;
    }
    actions->parent = parent;
    actions->view = view;
    actions->path = std::move(path);
    actions->selected = std::move(selected);
    actions->report = std::move(report);
    auto *control = actions->control = gtk_menu_button_new();
    gtk_menu_button_set_label(GTK_MENU_BUTTON(control), "Excerpts");
    if (!active(parent))
        focus(parent, GTK_WIDGET(parent));
    actions->store = active(parent)->store;
    if (actions->store.expired()) {
        gtk_widget_set_visible(control, false);
        return control;
    }
    g_object_set_data_full(G_OBJECT(view), "temper-excerpt-actions", new std::shared_ptr<Actions>(actions),
                           [](gpointer data) { delete static_cast<std::shared_ptr<Actions> *>(data); });
    auto state = actions->store.lock();
    std::erase_if(state->windows, [](const auto &item) { return item.expired(); });
    state->windows.push_back(actions);
    actions->build();
    return control;
}
} // namespace temper::excerpt
