#include "saved_windows_ui.hpp"
#include "file_access.hpp"
#include "ui.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <ranges>

namespace temper {
namespace {
using namespace std;
using namespace ui;

string count_text(size_t n, const char *unit) {
    return to_string(n) + " " + unit + (n == 1 ? "" : "s");
}

using Rect = array<double, 4>; // left, top, right, bottom in the unit rectangle
struct Diagram {
    vector<Rect> panes;
    string shape;
};

// Consume the anonymous preorder stream backwards. Weight each side by its
// leaf count so a long chain of nested splits still has visible panes.
Diagram diagram(const SavedPage &page) {
    if (page.nodes.size() > 127)
        return {};
    vector<Diagram> stack;
    for (auto node : page.nodes | views::reverse) {
        if (node == SavedSplit::Pane) {
            stack.push_back({{{0, 0, 1, 1}}, "pane"});
            continue;
        }
        if (stack.size() < 2)
            return {};
        auto first = std::move(stack.back());
        stack.pop_back();
        auto &second = stack.back();
        auto axis = node == SavedSplit::Columns ? 0 : 1;
        double split = double(first.panes.size()) / (first.panes.size() + second.panes.size());
        for (auto &pane : first.panes)
            for (int i : {axis, axis + 2})
                pane[i] *= split;
        for (auto pane : second.panes) {
            for (int i : {axis, axis + 2})
                pane[i] = split + pane[i] * (1 - split);
            first.panes.push_back(pane);
        }
        first.shape = (axis ? "rows(" : "columns(") + first.shape + ", " + second.shape + ")";
        second = std::move(first);
    }
    return stack.size() == 1 ? std::move(stack.front()) : Diagram{};
}

GtkWidget *thumbnail(Diagram layout, const string &name) {
    auto *area = styled(gtk_drawing_area_new(), "accent");
    gtk_widget_set_size_request(area, 136, 76);
    gtk_widget_set_valign(area, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(area, layout.shape.c_str());
    gtk_accessible_update_property(GTK_ACCESSIBLE(area), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                   (name + " · " + layout.shape).c_str(), -1);
    gtk_drawing_area_set_draw_func(
        GTK_DRAWING_AREA(area),
        [](GtkDrawingArea *area, cairo_t *cr, int w, int h, gpointer p) {
            GdkRGBA color{};
            gtk_widget_get_color(GTK_WIDGET(area), &color);
            for (auto r : static_cast<Diagram *>(p)->panes) {
                double x = round(r[0] * w), y = round(r[1] * h);
                double width = round(r[2] * w) - x, height = round(r[3] * h) - y;
                double gap = min(width, height) < 5 ? .25 : 1.5;
                cairo_rectangle(cr, x + gap, y + gap, width - 2 * gap, height - 2 * gap);
            }
            cairo_set_source_rgba(cr, color.red, color.green, color.blue, .18);
            cairo_fill_preserve(cr);
            cairo_set_source_rgba(cr, color.red, color.green, color.blue, .96);
            cairo_set_line_width(cr, 1);
            cairo_stroke(cr);
        },
        new Diagram(std::move(layout)), [](gpointer p) { delete static_cast<Diagram *>(p); });
    return area;
}

GtkDropDown *dropdown(GtkWidget *line, const char *name, Action changed) {
    auto *widget =
        add(line, expand(gtk_drop_down_new(
                      nullptr, gtk_property_expression_new(GTK_TYPE_STRING_OBJECT, nullptr, "string"))));
    gtk_accessible_update_property(GTK_ACCESSIBLE(widget), GTK_ACCESSIBLE_PROPERTY_LABEL, name, -1);
    g_signal_connect_data(
        widget, "notify::selected", G_CALLBACK(+[](GtkDropDown *, GParamSpec *, gpointer data) {
            auto action = *static_cast<Action *>(data);
            action();
        }),
        new Action(std::move(changed)), [](gpointer p, GClosure *) { delete static_cast<Action *>(p); },
        G_CONNECT_DEFAULT);
    return GTK_DROP_DOWN(widget);
}

struct Picker : enable_shared_from_this<Picker> {
    GtkWindow *dialog{};
    GtkDropDown *chooser{}, *tab{};
    GtkWidget *refresh{}, *inspect{}, *copy_id{}, *restore{}, *message{}, *cards{}, *starting{}, *import{};
    SavedList list;
    SavedStart start;
    vector<SavedWindow> windows;
    optional<SavedWindow> reviewed;
    unsigned generation = 0, saved = 0;
    bool busy = false, closed = false;

    const SavedWindow *selection() const {
        auto i = gtk_drop_down_get_selected(chooser);
        return i < windows.size() ? &windows[i] : nullptr;
    }

    void say(const string &text, bool error = false) {
        gtk_label_set_text(GTK_LABEL(message), text.c_str());
        if (error)
            gtk_widget_add_css_class(message, "bad");
        else
            gtk_widget_remove_css_class(message, "bad");
    }

    void controls(bool working) {
        busy = working;
        bool selected = !busy && selection();
        gtk_widget_set_sensitive(refresh, !busy);
        gtk_widget_set_sensitive(import, !busy);
        for (auto *button : {GTK_WIDGET(chooser), inspect, copy_id})
            gtk_widget_set_sensitive(button, selected);
        gtk_widget_set_sensitive(starting, !busy);
        gtk_widget_set_sensitive(cards, !busy);
        gtk_widget_set_sensitive(restore, selected && reviewed.has_value());
    }

    void reset() {
        ++generation;
        reviewed.reset();
        saved = 0;
        clear(cards);
        visible(starting, false);
        gtk_drop_down_set_model(tab, nullptr);
    }

    void inventory() {
        for (unsigned i = 0; i < windows.size(); ++i) {
            const auto &item = windows[i];
            size_t panes = 0;
            for (auto &page : item.pages)
                panes += count(page.nodes.begin(), page.nodes.end(), SavedSplit::Pane);
            auto *card = add(cards, styled(gtk_button_new(), "card"));
            if (&item == selection())
                gtk_widget_add_css_class(card, "selected");
            auto *line = row(16);
            gtk_button_set_child(GTK_BUTTON(card), line);
            auto *info = add(line, expand(column(4)));
            add(info, label("Window " + to_string(item.id), "heading"));
            add(info, label(item.modified, "caption"));
            add(line, label(count_text(item.pages.size(), "tab") + "   ·   " + count_text(panes, "pane")));
            add(line, gtk_image_new_from_icon_name("go-next-symbolic"));
            connect(card, "clicked", [weak = weak_from_this(), version = generation, i] {
                if (auto self = weak.lock();
                    self && !self->closed && !self->busy && version == self->generation) {
                    gtk_drop_down_set_selected(self->chooser, i);
                    self->read(true);
                }
            });
        }
    }

    void selected() {
        if (closed || busy)
            return;
        reset();
        inventory();
        controls(false);
        say(selection() ? "Inspect this window to choose a starting tab." : "No saved windows available.");
    }

    void highlight() {
        if (closed || !reviewed)
            return;
        unsigned active = gtk_drop_down_get_selected(tab);
        if (!active)
            active = saved;
        unsigned index = 0;
        for (auto *card = gtk_widget_get_first_child(cards); card; card = gtk_widget_get_next_sibling(card)) {
            if (++index == active)
                gtk_widget_add_css_class(card, "selected");
            else
                gtk_widget_remove_css_class(card, "selected");
        }
    }

    void display(SavedWindow window) {
        auto &pages = window.pages;
        vector<Diagram> diagrams;
        size_t total = 0;
        if (!pages.empty() && pages.size() <= 64)
            for (auto &page : pages) {
                auto &layout = diagrams.emplace_back(diagram(page));
                total += layout.panes.size();
                if (layout.panes.empty() || total > 64)
                    break;
                if (page.active)
                    saved = diagrams.size();
            }
        if (diagrams.empty() || diagrams.size() != pages.size() || diagrams.back().panes.empty() ||
            total > 64 || window.revision.empty())
            return say("This layout is incomplete. Refresh and inspect another saved window.", true);

        string original = "Saved selection";
        if (saved)
            original += " · Tab " + to_string(saved);
        g_autoptr(GtkStringList) tabs = gtk_string_list_new(nullptr);
        gtk_string_list_append(tabs, original.c_str());
        for (unsigned i = 1; i <= diagrams.size(); ++i) {
            auto &layout = diagrams[i - 1];
            auto title = "Tab " + to_string(i) + " · " + count_text(layout.panes.size(), "pane");
            gtk_string_list_append(tabs, title.c_str());
            auto *card = add(cards, styled(gtk_button_new(), "card"));
            auto *line = row(16);
            gtk_button_set_child(GTK_BUTTON(card), line);
            auto *description = expand(column(5));
            gtk_widget_set_valign(description, GTK_ALIGN_CENTER);
            add(description, label(title, "heading"));
            add(description, label(layout.shape, "caption"));
            add(line, thumbnail(std::move(layout), title));
            add(line, description);
            if (saved == i)
                add(line, label("Saved", "accent"));
            connect(card, "clicked", [weak = weak_from_this(), version = generation, i] {
                if (auto self = weak.lock();
                    self && !self->closed && !self->busy && version == self->generation && self->reviewed)
                    gtk_drop_down_set_selected(self->tab, i);
            });
        }
        say(count_text(pages.size(), "tab") + "   ·   " + count_text(total, "pane") +
            (saved ? "   ·   Saved on tab " + to_string(saved) : ""));
        reviewed = std::move(window);
        gtk_drop_down_set_model(tab, G_LIST_MODEL(tabs));
        gtk_drop_down_set_selected(tab, 0);
        visible(starting, reviewed->pages.size() > 1);
        highlight();
    }

    using Inventory = optional<vector<SavedWindow>>;
    void read(bool inspecting) {
        if (closed || busy || (inspecting && !selection()))
            return;
        unsigned id = selection() ? selection()->id : 0;
        reset();
        controls(true);
        say(inspecting ? "Inspecting saved window…" : "Loading saved windows…");
        local::background<Inventory>(
            GTK_WIDGET(dialog),
            [load = list]() -> Inventory {
                try {
                    return load();
                } catch (...) {
                    return nullopt;
                }
            },
            [weak = weak_from_this(), id, inspecting](Inventory result) {
                auto self = weak.lock();
                if (!self || self->closed)
                    return;
                self->loaded(std::move(result), id, inspecting);
                self->controls(false);
            });
    }

    void loaded(Inventory result, unsigned id, bool inspecting) {
        if (!result) {
            windows.clear();
            gtk_drop_down_set_model(chooser, nullptr);
            return say("Could not read saved windows. Try refreshing the list.", true);
        }
        auto found = ranges::find(*result, id, &SavedWindow::id);
        if (inspecting) {
            auto *current = selection();
            if (found == result->end() || !current || current->id != id ||
                current->revision != found->revision)
                return say("This window changed or is in use. Refresh and inspect it again.", true);
            return display(std::move(*found));
        }
        auto retained = found != result->end();
        unsigned index = retained ? found - result->begin() : 0;
        windows = std::move(*result);
        g_autoptr(GtkStringList) names = gtk_string_list_new(nullptr);
        for (auto &item : windows) {
            auto text = "Window " + to_string(item.id) + "   ·   " + item.modified + "   ·   " +
                        count_text(item.pages.size(), "tab");
            gtk_string_list_append(names, text.c_str());
        }
        gtk_drop_down_set_model(chooser, G_LIST_MODEL(names));
        if (windows.empty())
            return say("No saved windows available.");
        gtk_drop_down_set_selected(chooser, index);
        inventory();
        say(id && !retained ? "The previous window is unavailable. Inspect the new selection."
                            : "Inspect this window to choose a starting tab.");
    }

    void open() {
        if (closed || busy || !reviewed || !selection() || reviewed->id != selection()->id)
            return;
        auto index = gtk_drop_down_get_selected(tab);
        if (index > reviewed->pages.size())
            return;
        controls(true);
        auto snapshot = std::move(*reviewed);
        reviewed.reset();
        string error;
        try {
            error = start(snapshot, index);
        } catch (...) {
            error = "Could not open this saved window. Refresh and try again.";
        }
        if (closed)
            return;
        if (error.empty())
            return gtk_window_destroy(dialog);
        reset();
        controls(false);
        say(error, true);
    }
};
} // namespace

GtkWindow *saved_windows_dialog(GtkWindow *parent, SavedList list, SavedStart start,
                                std::function<void()> import_layout) {
    using namespace ui;
    auto p = make_shared<Picker>();
    p->list = std::move(list);
    p->start = std::move(start);
    auto *body = pad(column(10), 16);
    p->dialog = ui::dialog(parent, "Saved windows", 620, 500, body);
    auto *header = add(body, row());
    add(header, expand(label("Saved windows", "title")));
    p->copy_id = add(header, button("Copy ID", [p] {
                         if (!p->closed && !p->busy && p->selection()) {
                             copy(p->copy_id, to_string(p->selection()->id));
                             p->say("Window ID copied.");
                         }
                     }));
    p->refresh = add(header, button("Refresh", [p] { p->read(false); }));
    add(body, label("Open fresh shells in a new window. Your current window stays open.", "caption"));
    auto *line = add(body, row(10));
    p->chooser = dropdown(line, "Saved window", [p] { p->selected(); });
    gtk_drop_down_set_enable_search(p->chooser, true);
    gtk_drop_down_set_search_match_mode(p->chooser, GTK_STRING_FILTER_MATCH_MODE_SUBSTRING);
    p->inspect = add(line, button("Inspect", [p] { p->read(true); }));
    p->message = add(body, label(""));
    gtk_label_set_selectable(GTK_LABEL(p->message), true);
    gtk_label_set_wrap(GTK_LABEL(p->message), true);
    gtk_label_set_wrap_mode(GTK_LABEL(p->message), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_ellipsize(GTK_LABEL(p->message), PANGO_ELLIPSIZE_NONE);
    p->cards = column(8);
    add(body, scroll(p->cards));
    p->starting = add(body, row(10));
    add(p->starting, label("Start on"));
    p->tab = dropdown(p->starting, "Starting tab", [p] { p->highlight(); });
    auto *footer = add(body, row());
    p->import = add(footer, button("Import an Anvil or Forge layout", [p, action = std::move(import_layout)] {
                        if (p->closed || p->busy || !action)
                            return;
                        gtk_window_destroy(p->dialog);
                        action();
                    }));
    add(footer, expand(label("")));
    add(footer, button("Close", [p] {
            if (!p->closed)
                gtk_window_destroy(p->dialog);
        }));
    p->restore = add(footer, styled(button("Open in New Window", [p] { p->open(); }), "suggested-action"));
    connect(GTK_WIDGET(p->dialog), "unmap", [p] { p->closed = true; });
    p->read(false);
    gtk_window_present(p->dialog);
    return p->dialog;
}
} // namespace temper
