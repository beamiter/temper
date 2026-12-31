#include "excerpt_ui.hpp"
#include "files.hpp"
#include "git_changes.hpp"
#include "git_history.hpp"
#include "ide.hpp"
#include "links.hpp"
#include "media.hpp"
#include "notebook.hpp"
#include "review.hpp"
#include "tab_filter.hpp"
#include "window.hpp"
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <limits>
#include <optional>
#include <termios.h>
#include <unistd.h>

namespace temper {
using namespace ui;
using namespace std;

string Tab::title() const {
    if (privacy)
        return "Private";
    if (!custom.empty())
        return custom;
    auto title = current->term->title();
    if (!title.empty())
        return title;
    auto path = current->term->cwd();
    auto name = filesystem::path(path).filename().string();
    return name.empty() ? "/" : take(g_utf8_make_valid(name.c_str(), -1));
}
string Window::cwd() const {
    return active() ? active()->term->cwd() : launch.cwd;
}
bool Window::has(Pane *p) const {
    // A terminal may outlive its GTK siblings. Adjustment signals and
    // delayed command completions must stop before widget teardown begins.
    if (closing)
        return false;
    for (auto &t : groups)
        for (auto &item : t->panes)
            if (item.get() == p)
                return true;
    return false;
}
Tab *Window::make_tab(const Tab *source) {
    auto item = make_unique<Tab>();
    // Inherit privacy before the tab can be observed by GTK or session saving.
    if (source) {
        item->privacy = source->privacy;
        item->custom = source->custom;
    }
    auto *tab = groups.emplace_back(std::move(item)).get();
    tab->page = expand(column(0), true);
    gtk_stack_add_child(GTK_STACK(stack), tab->page);
    return tab;
}
void Window::new_tab(string mode, string directory, Strings args, int directory_fd) {
    if (directory.empty())
        directory = cwd();
    if (mode.empty())
        mode = launch.mode.empty() ? cfg.terminal_mode : launch.mode;
    auto *tab = make_tab();
    auto *p = make_pane(tab, mode, directory, std::move(args), directory_fd);
    add(tab->page, p->root);
    focus(p);
}
void Window::duplicate_tab(Tab *source) {
    if (closing || !source || !ranges::any_of(groups, [source](auto &tab) { return tab.get() == source; }) ||
        !source->current)
        return;
    auto *pane = source->current;
    auto directory = pane->term->cwd();
    error_code ec;
    if (!filesystem::path(directory).is_absolute() || !filesystem::is_directory(directory, ec) ||
        access(directory.c_str(), X_OK))
        directory = g_get_home_dir();
    auto *copy = make_tab(source);
    // Always start a fresh configured shell, including for SSH and IDE tabs.
    auto *p = make_pane(copy, pane->mode, directory, {});
    add(copy->page, p->root);
    focus(p);
}
Pane *Window::make_pane(Tab *tab, string mode, string dir, Strings args, int directory_fd) {
    auto *p = tab->panes.emplace_back(make_unique<Pane>()).get();
    p->tab = tab;
    if (!tab->current)
        tab->current = p;
    p->mode = mode;
    p->external = !args.empty();
    p->root = styled(expand(column(0), true), "pane");
    p->header = add(p->root, styled(row(3), "pane-header"));
    p->title = add(p->header, expand(pad(label(mode, "caption"), 5)));
    add(p->header, icon("view-fullscreen-symbolic", "Zoom pane", [this, p] {
            focus(p);
            zoom();
        }));
    add(p->header, icon("window-close-symbolic", "Close pane", [this, p] { close(p); }));
    p->nav = add(p->root, styled(row(4), "navigation"));
    add(p->nav, icon("go-up-symbolic", "Previous command", [this, p] {
            if (!p->blocks.empty())
                navigate(p, p->index < 0 ? int(p->blocks.size()) - 1 : max(0, p->index - 1));
        }));
    add(p->nav, icon("go-down-symbolic", "Next command", [this, p] {
            if (p->index >= 0)
                navigate(p, p->index + 1);
        }));
    p->info = add(p->nav, expand(label("Live", "caption")));
    add(p->nav, icon("edit-copy-symbolic", "Copy current command", [p] {
            if (p->index >= 0 && safe_history_text(p->blocks[p->index].command))
                copy(p->root, p->blocks[p->index].command);
        }));
    add(p->nav, icon("edit-find-symbolic", "Find", [this, p] {
            focus(p);
            search();
        }));
    add(p->nav, button("Browse", [this, p] {
            focus(p);
            browse(p, p->index);
        }));
    p->live = add(p->nav, button("Live", [this, p] {
                      navigate(p, -1);
                      focus(p);
                  }));
    p->divider = add(p->root, expand(gtk_paned_new(GTK_ORIENTATION_VERTICAL), true));
    p->list = column(8);
    p->feed = scroll(pad(p->list, 10));
    gtk_paned_set_start_child(GTK_PANED(p->divider), p->feed);
    gtk_paned_set_resize_end_child(GTK_PANED(p->divider), false);
    gtk_paned_set_shrink_end_child(GTK_PANED(p->divider), false);
    p->term = make_shared<Terminal>();
    p->vim_ide = !launch.safe && !args.empty() && args.front() == "vim";
    if (p->vim_ide) {
        auto git = [this, p, weak = weak_ptr(p->term)](const optional<string> &query) {
            auto owner = weak.lock();
            if (!owner || closing || !has(p) || p->term != owner)
                return;
            if (p->tab->privacy)
                return notify("Git details are hidden in private tabs");
            if (query)
                git_history::show(win, owner->cwd(), *query);
            else
                git_changes(win, owner->cwd());
        };
        auto hidden = [this, p, weak = weak_ptr(p->term)] {
            auto owner = weak.lock();
            return !owner || closing || !has(p) || p->term != owner || p->tab->privacy;
        };
        auto keys = [this] {
            return ide_shortcuts(cfg, [this](guint key, guint mods) { return overrides_ide(key, mods); });
        };
        auto *toolbar =
            ide_toolbar(p->term, win,
                        {[git] { git(nullopt); }, [git](const string &query) { git(query); }, hidden, keys});
        gtk_box_insert_child_after(GTK_BOX(p->root), toolbar, p->nav);
    }
    auto *v = expand(p->term->widget(), true);
    // Draw the theme background behind the VTE glyph layer. Keeping it
    // separate leaves selected cells and applications' ANSI colors opaque.
    auto *surface = GTK_OVERLAY(gtk_overlay_new());
    auto *base = gtk_drawing_area_new();
    gtk_drawing_area_set_draw_func(
        GTK_DRAWING_AREA(base),
        [](GtkDrawingArea *area, cairo_t *cr, int, int, gpointer data) {
            auto *self = static_cast<Window *>(data);
            auto *vte = gtk_widget_get_next_sibling(GTK_WIDGET(area));
            if (!VTE_IS_TERMINAL(vte))
                return;
            GdkRGBA bg{};
            vte_terminal_get_color_background_for_draw(VTE_TERMINAL(vte), &bg);
            double alpha = self->cfg.opacity * (self->cfg.workspace_wallpaper ? .82 : 1.);
            cairo_set_source_rgba(cr, bg.red, bg.green, bg.blue, alpha);
            cairo_paint(cr);
        },
        this, nullptr);
    gtk_overlay_set_child(surface, base);
    gtk_overlay_add_overlay(surface, v);
    if (p->vim_ide && (args.size() == 1 || args[1] == "--"))
        ide_native(p->term, surface, args);
    if (!launch.safe && cfg.terminal_media && !p->external)
        attach_media(p->term->vte, surface);
    gtk_overlay_set_measure_overlay(surface, v, true);
    gtk_paned_set_end_child(GTK_PANED(p->divider), GTK_WIDGET(surface));
    vte_terminal_set_clear_background(p->term->vte, false);
    p->term->apply(cfg);
    drag_source(p->header, p);
    drop_pane(p);
    if (!launch.safe)
        install_links(win, p->term, !p->external);
    if (mode == "unified" && !launch.safe && !p->external)
        setup_block_menu(p);
    p->term->started = [this, p] {
        if (!has(p))
            return;
        if (p->tab->privacy)
            p->term->mark_running_private();
        p->running = true;
        if ((p->mode != "block" && p->mode != "chat") || p->blocks.empty())
            return layout(p);
        // A PTY resize just as a short command finishes can cause readline
        // to repaint the prompt over an unterminated final line. Expand
        // only if the very same command is still running after one tick.
        later(
            [this, p, weak = weak_ptr(p->term), sequence = p->term->running_sequence()] {
                auto owner = weak.lock();
                if (!owner || !sequence || owner->running_sequence() != sequence ||
                    !gtk_widget_get_root(owner->widget()))
                    return;
                if (!closing && has(p) && p->term == owner && p->running)
                    layout(p);
            },
            100);
    };
    p->term->completed = [this, p](Block b, long row) {
        if (has(p))
            complete(p, std::move(b), row);
    };
    p->term->exited = [this, p](int) {
        later([this, p, weak = weak_ptr(p->term)] {
            if (!closing && weak.lock() && has(p))
                close(p, true);
        });
    };
    // Keep callbacks scoped to the lifetime of the VTE widget. Pane addresses
    // stay stable when GTK re-parents a child or the tab vector grows.
    connect(v, "bell", [this, p] {
        if (has(p) && active() != p) {
            p->tab->bell = true;
            refresh_tabs();
        }
    });
    auto *focus_controller = gtk_event_controller_focus_new();
    g_signal_connect_data(
        focus_controller, "enter",
        G_CALLBACK(+[](GtkEventControllerFocus *, gpointer data) { (*static_cast<Action *>(data))(); }),
        new Action([this, p] {
            if (has(p) && active() != p)
                focus(p, false);
        }),
        [](gpointer data, GClosure *) { delete static_cast<Action *>(data); }, G_CONNECT_DEFAULT);
    gtk_widget_add_controller(p->root, focus_controller);
    // IME commits, dropped paths and programmatic pastes can edit the prompt
    // without an ordinary key press. A later Enter must target the new draft.
    if (mode == "block" || mode == "chat")
        g_signal_connect_data(
            v, "commit", G_CALLBACK(+[](VteTerminal *term, const char *, guint, gpointer data) {
                if (gtk_widget_get_root(GTK_WIDGET(term)))
                    (*static_cast<Action *>(data))();
            }),
            new Action([this, p] {
                if (has(p) && p->index >= 0)
                    clear_block_selection(p);
            }),
            [](gpointer data, GClosure *) { delete static_cast<Action *>(data); }, G_CONNECT_DEFAULT);
    if (args.empty()) {
        args = {cfg.shell};
        // A later settings reload only changes newly spawned shells.
        g_object_set_data_full(G_OBJECT(v), "temper-spawned-shell",
                               g_strdup(filesystem::path(cfg.shell).filename().c_str()), g_free);
    }
    p->term->spawn(dir, args, !p->external && !launch.safe, directory_fd);
    layout(p);
    return p;
}

// A page has exactly one root, either a pane or a split. Preserve both widget
// and PTY ownership across the small interval where the pane has no parent.
static void replace(GtkWidget *item, GtkWidget *replacement) {
    auto *parent = gtk_widget_get_parent(item);
    if (GTK_IS_PANED(parent)) {
        auto *paned = GTK_PANED(parent);
        if (gtk_paned_get_start_child(paned) == item)
            gtk_paned_set_start_child(paned, replacement);
        else
            gtk_paned_set_end_child(paned, replacement);
    } else {
        gtk_box_remove(GTK_BOX(parent), item);
        add(parent, replacement);
    }
}
void Window::insert(GtkWidget *original, GtkWidget *extra, GtkOrientation o) {
    gtk_window_set_focus(win, nullptr);
    int size =
        o == GTK_ORIENTATION_HORIZONTAL ? gtk_widget_get_width(original) : gtk_widget_get_height(original);
    auto *join = expand(gtk_paned_new(o), true);
    gtk_widget_add_css_class(join, "split");
    g_object_ref(original);
    replace(original, join);
    gtk_paned_set_start_child(GTK_PANED(join), original);
    g_object_unref(original);
    gtk_paned_set_end_child(GTK_PANED(join), extra);
    if (size > 2)
        gtk_paned_set_position(GTK_PANED(join), size / 2);
}
void Window::split(GtkOrientation o) {
    if (current->zoom)
        zoom();
    auto *old = active();
    auto *pane = make_pane(current, old->mode, cwd(), {});
    insert(old->root, pane->root, o);
    focus(pane);
}
void Window::detach(Pane *p) {
    gtk_window_set_focus(win, nullptr);
    auto *split = GTK_PANED(gtk_widget_get_parent(p->root));
    bool first = gtk_paned_get_start_child(split) == p->root;
    auto *sibling = first ? gtk_paned_get_end_child(split) : gtk_paned_get_start_child(split);
    g_object_ref(sibling);
    gtk_paned_set_start_child(split, nullptr);
    gtk_paned_set_end_child(split, nullptr);
    replace(GTK_WIDGET(split), sibling);
    g_object_unref(sibling);
}
// The other branch replaces the split being removed. Prefer a surviving
// leaf in that branch instead of changing focus across the entire tab.
static Pane *sibling_of(Pane *p) {
    auto *parent = GTK_PANED(gtk_widget_get_parent(p->root));
    auto *sibling = gtk_paned_get_start_child(parent);
    if (sibling == p->root)
        sibling = gtk_paned_get_end_child(parent);
    for (auto &leaf : p->tab->panes) {
        if (leaf->root == sibling || gtk_widget_is_ancestor(leaf->root, sibling))
            return leaf.get();
    }
    return nullptr;
}
void Window::move_pane() {
    if (current->panes.size() == 1)
        return;
    if (current->zoom)
        zoom();
    auto *p = active();
    auto &panes = current->panes;
    auto it = ranges::find_if(panes, [p](auto &item) { return item.get() == p; });
    auto *neighbor = sibling_of(p);
    g_object_ref(p->root);
    detach(p);
    auto *t = make_tab();
    t->privacy = p->tab->privacy;
    t->panes.push_back(std::move(*it));
    panes.erase(it);
    p->tab->current = neighbor ? neighbor : panes.front().get();
    t->current = p;
    p->tab = t;
    add(t->page, p->root);
    g_object_unref(p->root);
    focus(p);
}
void Window::zoom() {
    if (current->panes.size() == 1)
        return;
    current->zoom = !current->zoom;
    for (auto *child = active()->root; child != current->page; child = gtk_widget_get_parent(child)) {
        auto *parent = gtk_widget_get_parent(child);
        if (!GTK_IS_PANED(parent))
            continue;
        auto *s = GTK_PANED(parent);
        visible(gtk_paned_get_start_child(s) == child ? gtk_paned_get_end_child(s)
                                                      : gtk_paned_get_start_child(s),
                !current->zoom);
    }
    focus(active());
}
void Window::direction(bool vertical, int delta, bool resize) {
    if (current->zoom)
        zoom();
    if (resize) {
        for (auto *w = gtk_widget_get_parent(active()->root); GTK_IS_PANED(w); w = gtk_widget_get_parent(w)) {
            if ((gtk_orientable_get_orientation(GTK_ORIENTABLE(w)) == GTK_ORIENTATION_VERTICAL) == vertical) {
                auto *split = GTK_PANED(w);
                gtk_paned_set_position(split, max(0, gtk_paned_get_position(split) + delta * 32));
                break;
            }
        }
        return;
    }
    auto point = [this](Pane *pane) {
        graphene_rect_t box{};
        if (!gtk_widget_compute_bounds(pane->root, stack, &box))
            return graphene_point_t{};
        return graphene_point_t{box.origin.x + box.size.width / 2, box.origin.y + box.size.height / 2};
    };
    auto source = point(active());
    auto best = numeric_limits<double>::max();
    Pane *dest = nullptr;
    for (auto &p : current->panes) {
        auto center = point(p.get());
        auto dx = center.x - source.x, dy = center.y - source.y;
        auto distance = abs(dx) + abs(dy) + abs(vertical ? dx : dy);
        if ((vertical ? dy : dx) * delta > 1 && distance < best) {
            best = distance;
            dest = p.get();
        }
    }
    if (dest)
        focus(dest);
}
void Window::close(Pane *p, bool force) {
    if (!has(p))
        return;
    if (!force && p->term->busy()) {
        confirm("A foreground process is running. Close this pane?", [this, p, weak = weak_ptr(p->term)] {
            if (weak.lock())
                close(p, true);
        });
        return;
    }
    auto *t = p->tab;
    if (t->panes.size() == 1) {
        close_tab(t);
        return;
    }
    if (t->zoom) {
        focus(t->current);
        zoom();
    }
    if (t->current == p)
        t->current = sibling_of(p);
    auto it = ranges::find_if(t->panes, [p](auto &item) { return item.get() == p; });
    auto removed = std::move(*it);
    t->panes.erase(it);
    // Removal is now visible to callbacks, but the pane still owns its PTY.
    detach(removed.get());
    focus(active());
}
void Window::confirm_close_tab(Tab *t) {
    if (!ranges::any_of(t->panes, [](auto &p) { return p->term->busy(); }))
        return close_tab(t);
    confirm("Close this tab and stop its active processes?", [this, t, owner = weak_ptr(t->current->term)] {
        auto terminal = owner.lock();
        if (terminal && ranges::any_of(groups, [t](auto &i) { return i.get() == t; }) &&
            ranges::any_of(t->panes, [&](auto &p) { return p->term == terminal; }))
            close_tab(t);
    });
}

// Always derive traversal order from the split tree. Pane creation order
// changes after drag and drop, but the terminals and their PTYs stay alive.
void Window::rearrange(const string &action) {
    if (!current || closing)
        return;
    if (action == "move_tab_left" || action == "move_tab_right") {
        auto i = ranges::find_if(groups, [this](const auto &t) { return t.get() == current; });
        int step = action == "move_tab_left" ? -1 : 1;
        if (i == groups.end() || (step < 0 && i == groups.begin()) || (step > 0 && next(i) == groups.end()))
            return;
        if ((*(i + step))->pinned != current->pinned)
            return notify("Pinned tabs stay together");
        iter_swap(i, i + step);
        dirty = true;
        refresh_tabs();
        return;
    }
    if (current->panes.size() < 2)
        return notify("Split this tab first");
    if (current->zoom)
        zoom();
    auto *root = gtk_widget_get_first_child(current->page);
    vector<Pane *> order;
    auto visit = [&](auto &&self, GtkWidget *w, int width, int height) -> void {
        if (GTK_IS_PANED(w)) {
            auto *s = GTK_PANED(w);
            bool horizontal = gtk_orientable_get_orientation(GTK_ORIENTABLE(s)) == GTK_ORIENTATION_HORIZONTAL;
            if (action == "equalize_panes")
                gtk_paned_set_position(s, (horizontal ? width : height) / 2);
            if (horizontal)
                width /= 2;
            else
                height /= 2;
            self(self, gtk_paned_get_start_child(s), width, height);
            self(self, gtk_paned_get_end_child(s), width, height);
            return;
        }
        for (auto &p : current->panes)
            if (p->root == w)
                order.push_back(p.get());
    };
    visit(visit, root, gtk_widget_get_width(current->page), gtk_widget_get_height(current->page));
    dirty = true;
    if (action == "equalize_panes")
        return;
    auto i = ranges::find(order, active());
    if (i == order.end() || order.size() < 2)
        return;
    auto n = order.size();
    auto *peer = order[(size_t(i - order.begin()) + (action == "cycle_pane_focus_backward" ? n - 1 : 1)) % n];
    if (action != "swap_panes")
        return focus(peer);
    auto *p = active();
    auto *a = p->root;
    auto *b = peer->root;
    gtk_window_set_focus(win, nullptr);
    g_object_ref(a);
    g_object_ref(b);
    auto *placeholder = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    replace(a, placeholder);
    replace(b, a);
    replace(placeholder, b);
    g_object_unref(a);
    g_object_unref(b);
    focus(p);
}

void Window::close_tab(Tab *t) {
    auto it = ranges::find_if(groups, [t](auto &item) { return item.get() == t; });
    if (closing || it == groups.end())
        return;
    if (groups.size() == 1) {
        finish_close();
        return;
    }
    if (previous == t)
        previous = nullptr;
    if (current == t)
        current = previous ? previous : (groups.front().get() != t ? groups.front() : groups.back()).get();
    if (previous == current)
        previous = nullptr;
    auto removed = std::move(*it);
    groups.erase(it);
    gtk_stack_remove(GTK_STACK(stack), removed->page);
    focus(active());
}
void Window::focus(Pane *p, bool grab) {
    if (closing || !has(p))
        return;
    if (p->tab != current) {
        previous = current;
        current = p->tab;
    }
    current->current = p;
    excerpt::focus(win, current->privacy || launch.safe ? nullptr : p->term->widget());
    current->bell = false;
    gtk_stack_set_visible_child(GTK_STACK(stack), current->page);
    for (auto &i : current->panes) {
        visible(i->header, current->panes.size() > 1);
        if (i.get() == p)
            gtk_widget_add_css_class(i->root, "focused");
        else
            gtk_widget_remove_css_class(i->root, "focused");
    }
    if (grab)
        gtk_widget_grab_focus(p->term->widget());
    refresh_tabs();
    status_line();
    if (gtk_widget_get_visible(filebox))
        sidebar_files(true);
    dirty = true;
}
bool Window::matches(Tab *t, bool cycling) const {
    return match_tab({t->title(), int(t->panes.size()), t->pinned, t->marked, t->panes.size() > 1, t->privacy,
                      t == current},
                     tab_query, cycling);
}
void Window::cycle(int delta, int number) {
    vector<Tab *> list;
    for (auto &t : groups)
        if (matches(t.get(), true))
            list.push_back(t.get());
    if (list.empty())
        return;
    auto it = ranges::find(list, current);
    int n = list.size();
    int index = number             ? (number == 9 ? n - 1 : number - 1)
                : it == list.end() ? (delta > 0 ? 0 : n - 1)
                                   : (int(it - list.begin()) + delta + n) % n;
    if (index < n)
        focus(list[index]->current);
}
namespace {
// Keep the same title button across a focus change. Rebuilding it after
// the first press would lose GTK's double-click gesture on a background tab.
struct TabRow {
    Tab *tab;
    weak_ptr<Terminal> terminal;
    size_t panes;
    guint64 first_press = 0;
};

TabRow *tab_row(GtkWidget *button) {
    return button ? static_cast<TabRow *>(g_object_get_data(G_OBJECT(button), "temper-tab-row")) : nullptr;
}

void tab_menu(GtkGestureClick *click, int, double x, double y, Action *duplicate) {
    auto *group = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(click));
    gtk_gesture_set_state(GTK_GESTURE(click), GTK_EVENT_SEQUENCE_CLAIMED);
    auto *prior = gtk_root_get_focus(gtk_widget_get_root(group));
    auto *popover = gtk_popover_new();
    gtk_widget_set_parent(popover, group);
    gtk_popover_set_has_arrow(GTK_POPOVER(popover), false);
    auto *item = button("Duplicate tab", [popover, run = *duplicate] {
        if (!gtk_widget_get_root(popover))
            return;
        gtk_popover_popdown(GTK_POPOVER(popover));
        run();
    });
    gtk_popover_set_child(GTK_POPOVER(popover), styled(item, "flat"));
    // Escape must return typing to the same shell, even on a background tab's menu.
    if (prior && VTE_IS_TERMINAL(prior))
        g_signal_connect_object(popover, "closed", G_CALLBACK(+[](GtkPopover *, GtkWidget *widget) {
                                    if (gtk_widget_get_mapped(widget))
                                        gtk_widget_grab_focus(widget);
                                }),
                                prior, G_CONNECT_AFTER);
    connect(popover, "closed", [popover] {
        g_object_ref(popover);
        later([popover] {
            if (gtk_widget_get_parent(popover))
                gtk_widget_unparent(popover);
            g_object_unref(popover);
        });
    });
    GdkRectangle rect{int(x), int(y), 1, 1};
    gtk_popover_set_pointing_to(GTK_POPOVER(popover), &rect);
    gtk_popover_popup(GTK_POPOVER(popover));
}
} // namespace

void Window::refresh_tabs() {
    if (!current || closing)
        return;
    auto *dest = cfg.tab_placement == "top" ? top : tabs;
    clear(dest == top ? tabs : top);
    auto *prior = gtk_widget_get_first_child(dest);
    auto discard_tail = [&] {
        while (prior) {
            auto *removed = prior;
            prior = gtk_widget_get_next_sibling(prior);
            gtk_box_remove(GTK_BOX(dest), removed);
        }
    };
    int n = 0;
    for (auto &item : groups) {
        auto *t = item.get();
        if (!matches(t))
            continue;
        ++n;
        auto *group = prior;
        auto *go = group ? gtk_widget_get_first_child(group) : nullptr;
        auto *item_row = tab_row(go);
        if (!item_row || item_row->tab != t || item_row->terminal.lock() != t->current->term ||
            item_row->panes != t->panes.size()) {
            discard_tail();
            group = add(dest, row(0));
            if (dest == top)
                gtk_widget_set_size_request(group, 164, -1);
            go = add(group, expand(styled(button("", [this, t] { focus(t->current); }), "flat")));
            if (t->panes.size() == 1)
                drag_source(go, t->current);
            auto *click = gtk_gesture_click_new();
            gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), GDK_BUTTON_SECONDARY);
            gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(click), GTK_PHASE_CAPTURE);
            auto *duplicate = new Action([this, t, pane = t->current, weak = weak_ptr(t->current->term)] {
                auto owner = weak.lock();
                if (owner && has(pane) && pane->tab == t && pane->term == owner)
                    duplicate_tab(t);
            });
            g_signal_connect_data(
                click, "pressed", G_CALLBACK(tab_menu), duplicate,
                [](gpointer p, GClosure *) { delete static_cast<Action *>(p); }, G_CONNECT_DEFAULT);
            gtk_widget_add_controller(group, GTK_EVENT_CONTROLLER(click));
            auto *title = label("");
            gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_MIDDLE);
            gtk_button_set_child(GTK_BUTTON(go), title);
            g_object_set_data_full(G_OBJECT(go), "temper-tab-row",
                                   new TabRow{t, t->current->term, t->panes.size()},
                                   [](gpointer p) { delete static_cast<TabRow *>(p); });
            auto *press = gtk_gesture_click_new();
            gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(press), GDK_BUTTON_PRIMARY);
            gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(press), GTK_PHASE_CAPTURE);
            auto pressed = +[](GtkGestureClick *gesture, int count, double x, double y, Window *self) {
                auto *controller = GTK_EVENT_CONTROLLER(gesture);
                auto *button = gtk_event_controller_get_widget(controller);
                auto *item = tab_row(button);
                if (!item || self->closing)
                    return;
                auto mods = gtk_event_controller_get_current_event_state(controller);
                bool plain =
                    !(mods & gtk_accelerator_get_default_mod_mask()) && gtk_widget_contains(button, x, y);
                // A quick A-B-A sequence can be the second press seen by A.
                bool twice =
                    count == 2 && plain && item->first_press && item->first_press + 1 == self->pointer_press;
                item->first_press = count == 1 && plain ? self->pointer_press : 0;
                if (!twice || self->current != item->tab || item->terminal.lock() != self->active()->term)
                    return;
                gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
                self->rename();
            };
            g_signal_connect(press, "pressed", G_CALLBACK(pressed), this);
            gtk_widget_add_controller(go, GTK_EVENT_CONTROLLER(press));
            if (t->panes.size() > 1)
                add(group, label(to_string(t->panes.size()), "muted"));
            add(group, icon("window-close-symbolic", "Close tab", [this, t] { confirm_close_tab(t); }));
        } else {
            prior = gtk_widget_get_next_sibling(group);
        }
        gtk_widget_remove_css_class(group, t == current ? "tab-inactive" : "tab-active");
        styled(group, t == current ? "tab-active" : "tab-inactive");
        string prefix = t->bell ? "●  " : t->pinned ? "◆  " : t->marked ? "✓  " : "";
        auto text = t->title();
        gtk_label_set_text(GTK_LABEL(gtk_button_get_child(GTK_BUTTON(go))), (prefix + text).c_str());
        gtk_widget_set_tooltip_text(go, text.c_str());
    }
    discard_tail();
    if (!n)
        add(dest, pad(label("No matching tabs", "muted"), 12));
    if (dest == top)
        add(top, icon("list-add-symbolic", "New tab", [this] { new_tab(); }));
    gtk_window_set_title(win, (current->title() + " — Temper").c_str());
}

// Fail closed on a missing PTY, a changed executable (including exec), or a
// foreground job. A plain cooked input line is not an interactive line editor.
static string insertion_shell(Pane *pane) {
    if (!pane || pane->external || pane->running || pane->tab->privacy || !pane->term->alive() ||
        pane->term->busy() || !gtk_widget_get_mapped(pane->term->widget()))
        return {};
    auto *vte = pane->term->vte;
    auto *name = static_cast<const char *>(g_object_get_data(G_OBJECT(vte), "temper-spawned-shell"));
    if (!name || (string_view(name) != "bash" && string_view(name) != "zsh" && string_view(name) != "fish"))
        return {};
    auto *pty = media_pty(vte);
    if (!pty)
        pty = vte_terminal_get_pty(vte);
    int fd = pty ? vte_pty_get_fd(pty) : -1;
    termios mode{};
    auto group = tcgetpgrp(fd);
    if (group <= 0 || tcgetattr(fd, &mode) || (mode.c_lflag & (ECHO | ICANON)))
        return {};
    error_code ec;
    auto exe = filesystem::read_symlink("/proc/" + to_string(group) + "/exe", ec);
    if (ec || exe.filename() != name)
        return {};
    return name;
}

static string path_words(const Strings &paths, const string &shell) {
    string text;
    for (auto &path : paths) {
        if (!path.starts_with('/') || !safe_history_text(path))
            return {};
        if (shell == "fish") {
            // Fish treats two backslashes inside single quotes as one.
            text += '\'';
            for (char c : path) {
                if (c == '\\' || c == '\'')
                    text += '\\';
                text += c;
            }
            text += '\'';
        } else if (shell == "bash" || shell == "zsh")
            text += take(g_shell_quote(path.c_str()));
        else
            return {};
        text += ' ';
        if (text.size() > 64 * 1024)
            return {};
    }
    return text;
}

void Window::sidebar_files(bool show, bool focus_path) {
    visible(side_tabs, !show);
    visible(filebox, show);
    if (!show || !current)
        return;
    const auto here = [this]() -> string {
        return !closing && active() && !current->privacy && (!active()->external || active()->vim_ide) ? cwd()
                                                                                                       : "";
    };
    auto *panel = gtk_widget_get_first_child(filebox);
    if (panel) {
        follow_files(panel, here());
    } else {
        auto directory = here();
        auto capture = [this]() -> FilePathInsert {
            if (closing || launch.safe)
                return {};
            auto *pane = active();
            auto shell = insertion_shell(pane);
            if (shell.empty())
                return {};
            return [this, pane, shell, weak = weak_ptr(pane->term),
                    sequence = pane->term->last_sequence()](const Strings &paths) {
                auto owner = weak.lock();
                if (!owner || closing || !has(pane) || active() != pane || pane->term != owner ||
                    owner->last_sequence() != sequence)
                    return false;
                auto *focus = gtk_window_get_focus(win);
                auto text = path_words(paths, shell);
                if (text.empty() || !focus || !gtk_widget_is_ancestor(focus, filebox) ||
                    insertion_shell(pane) != shell)
                    return false;
                // Keep focus in Files. A held menu activation key must never
                // submit the draft. Escape explicitly returns to the terminal.
                owner->paste(text);
                return true;
            };
        };
        panel = add(filebox, files_panel(
                                 directory.empty() ? g_get_home_dir() : directory,
                                 [this](string dir) {
                                     if (!closing)
                                         new_tab({}, dir);
                                 },
                                 [this](string file) {
                                     if (closing || launch.safe || !active() || active()->external)
                                         return false;
                                     notebook(win, cwd(), std::move(file), cfg.shell);
                                     return true;
                                 },
                                 here, !launch.safe,
                                 [this](string path) {
                                     if (!closing && !launch.safe)
                                         new_tab("shell", filesystem::path(path).parent_path(),
                                                 {"vim", "--", path});
                                 },
                                 capture));
    }
    if (focus_path)
        focus_file_location(panel);
}
} // namespace temper
