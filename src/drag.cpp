#include "window.hpp"
#include <algorithm>
#include <array>

namespace temper {
namespace {
enum Edge { leftEdge, rightEdge, topEdge, bottomEdge, center };
constexpr std::array marks{"drop-left", "drop-right", "drop-top", "drop-bottom"};

Edge edge_at(GtkWidget *w, double x, double y) {
    int width = gtk_widget_get_width(w), height = gtk_widget_get_height(w);
    if (width <= 0 || height <= 0 || x < 0 || x >= width || y < 0 || y >= height)
        return center;
    std::array margins{x / width, 1 - x / width, y / height, 1 - y / height};
    auto closest = std::ranges::min_element(margins);
    return *closest > .26 ? center : Edge(closest - margins.begin());
}

void preview(GtkWidget *w, Edge edge) {
    for (size_t i = 0; i < marks.size(); ++i) {
        if (i == size_t(edge))
            gtk_widget_add_css_class(w, marks[i]);
        else
            gtk_widget_remove_css_class(w, marks[i]);
    }
}

using Drop = std::function<bool(VteTerminal *, Edge)>;
void enable_drop(GtkWidget *widget, bool pane, Drop action) {
    auto *target = gtk_drop_target_new(VTE_TYPE_TERMINAL, GDK_ACTION_MOVE);
    if (pane) {
        g_signal_connect(target, "motion", G_CALLBACK(+[](GtkDropTarget *, double x, double y, GtkWidget *w) {
                             auto edge = edge_at(w, x, y);
                             preview(w, edge);
                             return edge == center ? GdkDragAction(0) : GDK_ACTION_MOVE;
                         }),
                         widget);
        g_signal_connect(target, "leave",
                         G_CALLBACK(+[](GtkDropTarget *, GtkWidget *w) { preview(w, center); }), widget);
    }
    g_signal_connect_data(
        target, "drop",
        G_CALLBACK(+[](GtkDropTarget *target, const GValue *value, double x, double y, Drop *cb) -> gboolean {
            auto *widget = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(target));
            preview(widget, center);
            auto run = *cb;
            return run(VTE_TERMINAL(g_value_get_object(value)), edge_at(widget, x, y));
        }),
        new Drop(std::move(action)), [](gpointer p, GClosure *) { delete static_cast<Drop *>(p); },
        G_CONNECT_DEFAULT);
    gtk_widget_add_controller(widget, GTK_EVENT_CONTROLLER(target));
}
} // namespace

void Window::drag_source(GtkWidget *widget, Pane *pane) {
    // Carry a process-local object type. No URI, text, PID or serialized
    // pointer from a different window can identify a matching terminal.
    auto *source = gtk_drag_source_new();
    gtk_drag_source_set_actions(source, GDK_ACTION_MOVE);
    using Weak = std::weak_ptr<Terminal>;
    g_signal_connect_data(
        source, "prepare", G_CALLBACK(+[](GtkDragSource *, double, double, Weak *p) -> GdkContentProvider * {
            auto term = p->lock();
            return term ? gdk_content_provider_new_typed(VTE_TYPE_TERMINAL, term->vte) : nullptr;
        }),
        new Weak(pane->term), [](gpointer p, GClosure *) { delete static_cast<Weak *>(p); },
        G_CONNECT_DEFAULT);
    gtk_widget_add_controller(widget, GTK_EVENT_CONTROLLER(source));
}

void Window::drop_pane(Pane *target) {
    enable_drop(target->root, true,
                [this, target, weak = std::weak_ptr(target->term)](VteTerminal *v, Edge edge) {
                    if (closing || edge == center || weak.expired() || !has(target) ||
                        target->tab != current || current->zoom)
                        return false;
                    auto source = std::ranges::find_if(groups, [v](auto &t) {
                        return t->panes.size() == 1 && t->panes.front()->term->vte == v;
                    });
                    if (source == groups.end() || source->get() == current)
                        return false;
                    auto *old = source->get();
                    if (old->privacy != current->privacy || old->pinned || old->marked) {
                        notify("Use an unpinned, unmarked tab with matching privacy");
                        return false;
                    }
                    auto *pane = old->current;
                    g_object_ref(pane->root);
                    gtk_box_remove(GTK_BOX(old->page), pane->root);
                    gtk_stack_remove(GTK_STACK(stack), old->page);
                    pane->tab = current;
                    current->panes.push_back(std::move(old->panes.front()));
                    if (previous == old)
                        previous = nullptr;
                    groups.erase(source);

                    insert(target->root, pane->root,
                           edge == leftEdge || edge == rightEdge ? GTK_ORIENTATION_HORIZONTAL
                                                                 : GTK_ORIENTATION_VERTICAL);
                    if (edge == leftEdge || edge == topEdge) {
                        auto *split = GTK_PANED(gtk_widget_get_parent(target->root));
                        g_object_ref(target->root);
                        gtk_paned_set_end_child(split, nullptr);
                        gtk_paned_set_start_child(split, pane->root);
                        gtk_paned_set_end_child(split, target->root);
                        g_object_unref(target->root);
                    }
                    g_object_unref(pane->root);
                    focus(pane);
                    return true;
                });
}

void Window::drop_tabs(GtkWidget *box) {
    enable_drop(box, false, [this](VteTerminal *v, Edge) {
        if (closing || !current || current->panes.size() < 2)
            return false;
        for (auto &pane : current->panes) {
            if (pane->term->vte != v)
                continue;
            focus(pane.get());
            move_pane();
            return true;
        }
        return false;
    });
}
} // namespace temper
