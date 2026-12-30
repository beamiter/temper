#include "block_menu.hpp"
#include "review.hpp"
#include "window.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace temper {
namespace block_menu {
bool usable(std::string_view command) {
    return safe_history_text(command) && command != "[command too long to report]" &&
           command != "(command capture unavailable)" && command.find("\uFFFD") == std::string_view::npos;
}

int retained(std::span<const Block> records, std::uint64_t id) {
    int result = -1;
    if (id)
        for (size_t i = 0; i < records.size(); ++i)
            if (records[i].id == id) {
                if (result >= 0)
                    return -1;
                result = int(i);
            }
    return result;
}

int locate(std::span<const Block> records, std::span<const long> starts, long row, long lower, long prompt,
           const ReadRows &read) {
    // Rows are hints: reflow, erase and scrollback eviction can invalidate
    // them. Only claim an intact, unambiguous command and its complete lines.
    if (records.size() != starts.size() || row < lower || row >= prompt || lower < 0 ||
        prompt == std::numeric_limits<long>::max() || !read)
        return -1;
    int hit = -1;
    for (size_t i = 0; i < starts.size(); ++i) {
        long first = starts[i];
        if (first <= lower || first > prompt || row < first - 1 || row - first >= 3000)
            continue;
        const auto &b = records[i];
        if (!b.output_available || b.output_truncated || !usable(b.command))
            continue;
        // An unterminated line can share the next prompt. Do not attribute
        // that row (or any unverified gap up to the next command) to this run.
        auto lines = std::ranges::count(b.output, '\n');
        if (lines > prompt - first || row >= first + lines)
            continue;
        if (hit >= 0)
            return -1;
        hit = int(i);
    }
    if (hit < 0 || retained(records, records[hit].id) != hit)
        return -1;
    const auto &b = records[hit];
    auto first = starts[hit];
    auto heading = read(first - 1, first);
    if (heading.ends_with('\n'))
        heading.pop_back();
    if (heading.size() <= b.command.size() || !heading.ends_with(b.command) ||
        heading.find('\n') != std::string::npos)
        return -1;
    heading.resize(heading.size() - b.command.size());
    if (!read(prompt, prompt + 1).starts_with(heading))
        return -1;
    auto lines = std::ranges::count(b.output, '\n');
    if (lines && read(first, first + lines) != std::string_view(b.output).substr(0, b.output.rfind('\n') + 1))
        return -1;
    return hit;
}

int verified_row(Pane *p, long row) {
    using ui::take;
    auto *vte = p->term->vte;
    auto *a = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(vte));
    if (!a || g_object_get_data(G_OBJECT(vte), "temper-phone-alternate"))
        return -1;
    long prompt;
    vte_terminal_get_cursor_position(vte, nullptr, &prompt);
    int index = block_menu::locate(
        p->blocks, p->rows, row, long(gtk_adjustment_get_lower(a)), prompt,
        [vte, prompt](long start, long end) {
            if (start == prompt)
                return take(vte_terminal_get_text_range_format(vte, VTE_FORMAT_TEXT, start, 0, start,
                                                               vte_terminal_get_column_count(vte), nullptr));
            return take(vte_terminal_get_text_range_format(vte, VTE_FORMAT_TEXT, start, 0, end, 0, nullptr));
        });
    return index >= 0 && p->term->row_current(p->blocks[index].id) ? index : -1;
}
} // namespace block_menu

namespace {
using namespace ui;
using std::string;
using BuildMenu = std::function<GMenu *(GtkWidget *, double)>;

int unified_hit(Pane *p, double y) {
    auto *vte = p->term->vte;
    auto *a = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(vte));
    auto ch = vte_terminal_get_char_height(vte);
    if (!a || ch <= 0 || !std::isfinite(y) || y < 0 || y >= ch * vte_terminal_get_row_count(vte) ||
        g_object_get_data(G_OBJECT(vte), "temper-phone-alternate"))
        return -1;
    return block_menu::verified_row(p, long(std::floor(gtk_adjustment_get_value(a) + y / ch)));
}

void add_action(GMenu *menu, GSimpleActionGroup *actions, const char *id, const char *title, bool enabled,
                Action run) {
    g_autoptr(GSimpleAction) action = g_simple_action_new(id, nullptr);
    g_simple_action_set_enabled(action, enabled);
    g_signal_connect_data(
        action, "activate", G_CALLBACK(+[](GSimpleAction *, GVariant *, gpointer data) {
            auto invoke = *static_cast<Action *>(data);
            invoke();
        }),
        new Action(std::move(run)), [](gpointer data, GClosure *) { delete static_cast<Action *>(data); },
        G_CONNECT_DEFAULT);
    g_action_map_add_action(G_ACTION_MAP(actions), G_ACTION(action));
    g_menu_append(menu, title, ("temper-record." + string(id)).c_str());
}

void card_pressed(GtkGestureClick *gesture, int clicks, double x, double y, BuildMenu *build) {
    if (clicks != 1)
        return;
    auto *card = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(gesture));
    auto *target = gtk_widget_pick(card, x, y, GTK_PICK_DEFAULT);
    for (auto *child = target; child && child != card; child = gtk_widget_get_parent(child)) {
        if (GTK_IS_EDITABLE(child) || GTK_IS_POPOVER(child) ||
            gtk_widget_has_css_class(child, "block-filter"))
            return;
        if (GTK_IS_LABEL(child) && gtk_label_get_selectable(GTK_LABEL(child))) {
            // Let GtkLabel keep ownership of its selection and native copy
            // actions. Add record operations below those actions.
            g_autoptr(GMenu) menu = (*build)(child, y);
            gtk_label_set_extra_menu(GTK_LABEL(child), menu ? G_MENU_MODEL(menu) : nullptr);
            return;
        }
    }
    auto *head = gtk_widget_get_first_child(card);
    graphene_point_t at{float(x), float(y)}, point;
    if (!head || !gtk_widget_compute_point(card, head, &at, &point))
        return;
    g_autoptr(GMenu) menu = (*build)(head, y);
    if (!menu)
        return;
    gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
    auto *pop = gtk_popover_menu_new_from_model(G_MENU_MODEL(menu));
    // Keep the popover out of the card's child list: the final child is
    // the retained output label used by collapse and filtering.
    gtk_widget_set_parent(pop, head);
    GdkRectangle rect{int(point.x), int(point.y), 1, 1};
    gtk_popover_set_pointing_to(GTK_POPOVER(pop), &rect);
    gtk_popover_set_has_arrow(GTK_POPOVER(pop), false);
    // GtkPopover normally returns focus to the first button in its parent
    // box (the bookmark). Leave keyboard navigation in the same terminal.
    auto *prior = gtk_root_get_focus(gtk_widget_get_root(card));
    auto *pane = gtk_widget_get_ancestor(card, GTK_TYPE_PANED);
    if (prior && VTE_IS_TERMINAL(prior) && pane && gtk_widget_is_ancestor(prior, pane))
        g_signal_connect_object(pop, "closed", G_CALLBACK(+[](GtkPopover *, GtkWidget *widget) {
                                    if (gtk_widget_get_mapped(widget))
                                        gtk_widget_grab_focus(widget);
                                }),
                                prior, G_CONNECT_AFTER);
    connect(pop, "closed", [pop] {
        // GTK closes the menu before dispatching the selected GAction.
        // Keep its parent action group reachable until this event finishes.
        g_idle_add_full(
            G_PRIORITY_DEFAULT_IDLE,
            [](gpointer data) -> gboolean {
                auto *menu = GTK_WIDGET(data);
                if (gtk_widget_get_parent(menu))
                    gtk_widget_unparent(menu);
                return G_SOURCE_REMOVE;
            },
            g_object_ref(pop), g_object_unref);
    });
    gtk_popover_popup(GTK_POPOVER(pop));
}

void unified_menu(VteTerminal *term, const VteEventContext *context, BuildMenu *build) {
    // VTE decides whether a context click belongs to the application. Do
    // not put a capture gesture on the PTY or replace another native menu.
    constexpr auto key = "temper-record-model";
    auto *current = vte_terminal_get_context_menu_model(term);
    if (!context) {
        if (current && current == g_object_get_data(G_OBJECT(term), key))
            vte_terminal_set_context_menu_model(term, nullptr);
        g_object_set_data(G_OBJECT(term), key, nullptr);
        return;
    }
    double x, y;
    if (current || vte_terminal_get_context_menu(term) || !vte_event_context_get_coordinates(context, &x, &y))
        return;
    g_autoptr(GMenu) menu = (*build)(GTK_WIDGET(term), y);
    if (menu) {
        g_object_set_data(G_OBJECT(term), key, menu);
        vte_terminal_set_context_menu_model(term, G_MENU_MODEL(menu));
    }
}
} // namespace

void Window::setup_block_menu(Pane *p, GtkWidget *card) {
    if (card && (p->blocks.empty() || !p->blocks.back().id))
        return;
    const auto card_id = card ? p->blocks.back().id : 0;
    auto valid = [this, p, weak = std::weak_ptr(p->term)] {
        auto term = weak.lock();
        return term && has(p) && p->term == term && !p->external && !p->tab->privacy && !p->running &&
               term->alive() && !term->busy() && gtk_widget_get_mapped(p->root);
    };
    auto build = new BuildMenu([this, p, valid, card_id](GtkWidget *host, double y) -> GMenu * {
        if (!valid())
            return nullptr;
        int index = card_id ? block_menu::retained(p->blocks, card_id) : unified_hit(p, y);
        if (index < 0)
            return nullptr;
        const auto id = p->blocks[index].id;
        if (active() != p)
            focus(p, false);
        if (!valid() || active() != p || block_menu::retained(p->blocks, id) != index)
            return nullptr;
        const auto &record = p->blocks[index];
        auto resolve = [this, p, valid, card_id, y, id, tab = p->tab, version = p->term->last_sequence()] {
            if (!valid() || active() != p || p->tab != tab || version != p->term->last_sequence())
                return -1;
            int i = block_menu::retained(p->blocks, id);
            if (!card_id && i >= 0 && i != unified_hit(p, y))
                return -1;
            return i;
        };
        auto *menu = g_menu_new();
        g_autoptr(GSimpleActionGroup) actions = g_simple_action_group_new();
        auto item = [&](const char *name, const char *title, bool enabled, std::function<void(int)> fn) {
            add_action(menu, actions, name, title, enabled, [this, valid, resolve, fn = std::move(fn)] {
                int i = resolve();
                if (i >= 0)
                    fn(i);
                else if (valid() && !closing)
                    notify("Command no longer available. Reopen the menu.");
            });
        };
        if (!card_id && vte_terminal_get_has_selection(p->term->vte))
            item("selection", "Copy selected text", true, [p](int) {
                if (vte_terminal_get_has_selection(p->term->vte))
                    vte_terminal_copy_clipboard_format(p->term->vte, VTE_FORMAT_TEXT);
            });
        const bool safe = block_menu::usable(record.command);
        item("command", "Copy command", safe, [p](int i) { copy(p->root, p->blocks[i].command); });
        item("output", "Copy output", record.output_available && !record.output.empty(),
             [p](int i) { copy(p->root, p->blocks[i].output); });
        item("bookmark", record.pinned ? "Remove bookmark" : "Bookmark command", true,
             [this, p, pinned = record.pinned](int i) {
                 if (p->blocks[i].pinned == pinned)
                     toggle_pin(p, i);
             });
        item("review", "Review command", true, [this, p, id](int) { review_records(p, {id}, -1); });
        auto pair = resolve_comparison(&p->blocks, {id});
        auto earlier = pair.size() == 2 ? pair.front()->id : 0;
        item("compare", "Compare with previous run",
             earlier && pair.front()->output_available && record.output_available,
             [this, p, id, earlier](int) {
                 auto current = resolve_comparison(&p->blocks, {id});
                 if (current.size() != 2 || current.front()->id != earlier)
                     return notify("Previous run no longer available");
                 review_records(p, {earlier, id}, review_compare);
             });
        if (auto ids = block_menu::range_ids(p, id); !ids.empty()) {
            auto chosen = [p, id, ids]() -> int {
                if (block_menu::range_ids(p, id) != ids || resolve_selection(&p->blocks, ids).empty())
                    return -1;
                return block_menu::retained(p->blocks, ids.front());
            };
            item("copy-range", "Copy selected blocks", true, [this, p, chosen, count = ids.size()](int) {
                int first = chosen();
                if (first < 0)
                    return notify("Selection changed. Clipboard unchanged.");
                auto text = card_transcript(std::span(p->blocks).subspan(first, count));
                if (!text)
                    return notify("A snapshot is missing. Clipboard unchanged.");
                copy(p->root, *text);
            });
            item("review-range", "Review selected blocks", ids.size() <= 64, [this, p, chosen, ids](int) {
                if (chosen() < 0)
                    return notify("Selection no longer available");
                review_records(p, ids, -1);
            });
        }
        if (card_id) {
            auto ids = block_menu::deletion_targets(p, id);
            if (!ids.empty()) {
                auto title =
                    ids.size() == 1 ? "Delete block" : "Delete " + std::to_string(ids.size()) + " blocks";
                item("delete", title.c_str(), true, [this, p, id, ids, resolve](int) {
                    // Let GTK finish closing the menu before removing its host.
                    later([this, p, id, ids, resolve] {
                        if (resolve() < 0)
                            return;
                        if (block_menu::deletion_targets(p, id) != ids || !block_menu::remove_records(p, ids))
                            return notify("Selection changed. Nothing deleted.");
                        layout(p);
                        gtk_widget_grab_focus(p->term->widget());
                        notify(block_menu::undo_hint);
                    });
                });
            }
        }
        item("insert", "Insert at prompt", safe, [this, p](int i) { insert_record(p, i); });
        gtk_widget_insert_action_group(host, "temper-record", G_ACTION_GROUP(actions));
        return menu;
    });
    auto dispose = +[](gpointer ptr, GClosure *) { delete static_cast<BuildMenu *>(ptr); };
    if (card) {
        auto *click = gtk_gesture_click_new();
        gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), GDK_BUTTON_SECONDARY);
        gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(click), GTK_PHASE_CAPTURE);
        g_signal_connect_data(click, "pressed", G_CALLBACK(card_pressed), build, dispose, G_CONNECT_DEFAULT);
        gtk_widget_add_controller(card, GTK_EVENT_CONTROLLER(click));
    } else
        g_signal_connect_data(p->term->vte, "setup-context-menu", G_CALLBACK(unified_menu), build, dispose,
                              G_CONNECT_DEFAULT);
}
} // namespace temper
