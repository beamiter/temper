#include "blocks.hpp"
#include "block_filter.hpp"
#include "block_menu.hpp"
#include "eva_ui.hpp"
#include "gitbar.hpp"
#include "phone.hpp"
#include "review.hpp"
#include "window.hpp"

#include <algorithm>
#include <utility>

namespace temper {
namespace {
using namespace ui;
using std::string;
using std::to_string;

bool cards(const Pane *p) {
    return p->mode == "chat" || p->mode == "block";
}

int card_gap(bool compact) {
    return compact ? 2 : 4;
}

// Changing density moves cards even when their content is unchanged. Keep the
// first visible card in place, or keep following the live end after allocation.
void anchor_cards(GtkWidget *list) {
    auto *feed = gtk_widget_get_ancestor(list, GTK_TYPE_SCROLLED_WINDOW);
    if (!feed || !gtk_widget_get_first_child(list))
        return;
    auto *a = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(feed));
    const double top = gtk_adjustment_get_value(a);
    struct Anchor {
        bool bottom;
        double offset{};
        bool wait = true;
    };
    GtkWidget *target = list;
    double offset = 0;
    if (top + gtk_adjustment_get_page_size(a) + .5 < gtk_adjustment_get_upper(a)) {
        for (auto *card = gtk_widget_get_first_child(list); card; card = gtk_widget_get_next_sibling(card)) {
            graphene_rect_t bounds;
            if (!gtk_widget_compute_bounds(card, list, &bounds))
                continue;
            double y = bounds.origin.y + gtk_widget_get_margin_top(list);
            if (y + bounds.size.height > top) {
                target = card;
                offset = top - y;
                break;
            }
        }
        if (target == list)
            return;
    }
    // The callback belongs to the anchor widget. Removing that card also
    // discards the pending scroll, without retaining any output.
    gtk_widget_add_tick_callback(
        target,
        [](GtkWidget *target, GdkFrameClock *, gpointer data) -> gboolean {
            auto *anchor = static_cast<Anchor *>(data);
            if (std::exchange(anchor->wait, false))
                return G_SOURCE_CONTINUE;
            auto *feed = gtk_widget_get_ancestor(target, GTK_TYPE_SCROLLED_WINDOW);
            if (!feed)
                return G_SOURCE_REMOVE;
            auto *a = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(feed));
            graphene_rect_t bounds;
            auto *list = gtk_widget_get_parent(target);
            if (anchor->bottom)
                gtk_adjustment_set_value(a, gtk_adjustment_get_upper(a));
            else if (gtk_widget_compute_bounds(target, list, &bounds))
                gtk_adjustment_set_value(a,
                                         bounds.origin.y + gtk_widget_get_margin_top(list) + anchor->offset);
            return G_SOURCE_REMOVE;
        },
        new Anchor{target == list, offset}, [](gpointer data) { delete static_cast<Anchor *>(data); });
}

GtkAdjustment *scroll_offset(Pane *p) {
    return cards(p) ? gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(p->feed))
                    : gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(p->term->vte));
}

bool reading(Pane *p) {
    auto *a = scroll_offset(p);
    return p->index >= 0 || (a && gtk_adjustment_get_value(a) + gtk_adjustment_get_page_size(a) + .5 <
                                      gtk_adjustment_get_upper(a));
}

string duration(const Block &b) {
    if (b.duration_ms < 1000)
        return to_string(b.duration_ms) + " ms";
    return to_string(b.duration_ms / 1000) + "." + to_string(b.duration_ms % 1000 / 100) + " s";
}

string outcome(const Block &b) {
    if (b.status == 0)
        return "OK";
    if (b.status < 0)
        return "Unknown";
    if (is_interrupted(b.status))
        return "Stopped";
    return "Exit " + to_string(b.status);
}

constexpr const char *review_key = "temper-review-ids";
void forget_review(Pane *p) {
    g_object_set_data(G_OBJECT(p->root), review_key, nullptr);
}

const ReviewIds *remembered(Pane *p) {
    return p->tab->privacy ? nullptr
                           : static_cast<const ReviewIds *>(g_object_get_data(G_OBJECT(p->root), review_key));
}

void update_info(Pane *p) {
    string info = reading(p) ? "Reading history" : "Live";
    if (p->index >= 0 && p->index < int(p->blocks.size())) {
        const auto &b = p->blocks[p->index];
        info += "   " + to_string(p->index + 1) + "/" + to_string(p->blocks.size()) +
                (b.pinned ? "   ★ " : "   ") + b.command;
    } else if (p->running) {
        info += "   Running";
    } else if (!p->blocks.empty()) {
        info += "   " + to_string(p->blocks.size()) + (p->blocks.size() == 1 ? " command" : " commands");
    }
    if (auto *ids = remembered(p); ids && !ids->empty())
        info = to_string(ids->size()) + " checked in Review   ·   " + info;
    if (p->unread)
        info = to_string(p->unread) + " unread   ·   " + info;
    if (info != gtk_label_get_text(GTK_LABEL(p->info)))
        gtk_label_set_text(GTK_LABEL(p->info), info.c_str());
    gtk_widget_set_tooltip_text(p->live, "Return to live");
}

void show_pin(GtkWidget *button, bool pinned) {
    gtk_button_set_icon_name(GTK_BUTTON(button), pinned ? "starred-symbolic" : "non-starred-symbolic");
    gtk_widget_set_tooltip_text(button, pinned ? "Unpin command" : "Pin command");
}

constexpr auto branch_key = "temper-card-branch";
void show_branch(GtkWidget *card, const Block &record, bool hidden) {
    auto *chip = GTK_WIDGET(g_object_get_data(G_OBJECT(card), branch_key));
    const bool show = !hidden && !record.private_record && !record.branch.empty();
    gtk_label_set_text(GTK_LABEL(chip), show ? ("Git  " + record.branch).c_str() : "");
    gtk_widget_set_tooltip_text(
        chip, show ? ("Git HEAD observed after completion in the command directory\n" + record.branch).c_str()
                   : nullptr);
    visible(chip, show);
}

} // namespace

void set_card_branch_privacy(Pane *p, bool hidden) {
    if (!cards(p))
        return;
    cancel_card_branches(G_OBJECT(p->root));
    auto *card = gtk_widget_get_first_child(p->list);
    for (const auto &record : p->blocks) {
        if (!card)
            break;
        show_branch(card, record, hidden);
        card = gtk_widget_get_next_sibling(card);
    }
}

bool Window::toggle_pin(Pane *p, int index) {
    auto &block = p->blocks[index];
    block.pinned = !block.pinned;
    if (cards(p)) {
        auto *card = gtk_widget_get_first_child(p->list);
        for (int i = 0; card && i < index; ++i)
            card = gtk_widget_get_next_sibling(card);
        if (card)
            show_pin(GTK_WIDGET(g_object_get_data(G_OBJECT(card), "temper-pin")), block.pinned);
    }
    update_info(p);
    return block.pinned;
}

namespace {
// Reserve room for the latest completion, then prefer pins, newest first.
// Compact in chronological order so retained cards keep their existing widgets.
bool trim(Pane *p, size_t limit) {
    constexpr size_t max_bytes = 16 * 1024 * 1024;
    auto size = [](const Block &b) {
        return b.command.size() + b.cwd.size() + b.output.size() + b.branch.size();
    };
    size_t count = p->blocks.size(), bytes = 0;
    for (const auto &b : p->blocks)
        bytes += size(b);
    if (count <= limit && bytes <= max_bytes)
        return false;

    std::vector<bool> drop(count);
    for (bool pinned : {false, true}) {
        for (size_t i = 0; i + 1 < p->blocks.size() && (count > limit || bytes > max_bytes); ++i) {
            if (p->blocks[i].pinned != pinned)
                continue;
            bytes -= size(p->blocks[i]);
            --count;
            drop[i] = true;
        }
    }

    int selection = -1;
    size_t dest = 0;
    auto *card = gtk_widget_get_first_child(p->list);
    for (size_t i = 0; i < drop.size(); ++i) {
        auto *next = card ? gtk_widget_get_next_sibling(card) : nullptr;
        if (drop[i]) {
            if (card)
                gtk_box_remove(GTK_BOX(p->list), card);
        } else {
            if (p->index == int(i))
                selection = int(dest);
            if (i != dest) {
                p->blocks[dest] = std::move(p->blocks[i]);
                p->rows[dest] = p->rows[i];
            }
            ++dest;
        }
        card = next;
    }
    p->blocks.resize(dest);
    p->rows.resize(dest);
    p->index = selection;
    return true;
}

void mark_selection(Pane *p) {
    int i = 0;
    for (auto *w = gtk_widget_get_first_child(p->list); w; w = gtk_widget_get_next_sibling(w), ++i) {
        if (i == p->index)
            gtk_widget_add_css_class(w, "selected");
        else
            gtk_widget_remove_css_class(w, "selected");
    }
}

// Track the exact retained records, not just their positions. Trimming can
// remove a card from the middle of a range while both endpoints survive.
struct CardRange {
    Pane *pane;
    GtkWidget *bar, *count;
    std::vector<std::uint64_t> ids;
    int anchor = -1, cursor = -1;
    std::uint64_t output_origin = 0;
    double start_y = 0;
    std::weak_ptr<Terminal> owner;

    explicit CardRange(Pane *p)
        : pane(p), bar(styled(row(), "navigation")), count(add(bar, expand(label("", "caption")))),
          owner(p->term) {
        gtk_box_insert_child_after(GTK_BOX(p->root), bar, p->nav);
        visible(bar, false);
    }

    int start() const {
        if (ids.empty())
            return -1;
        const auto &v = pane->blocks;
        auto it = std::find_if(v.begin(), v.end(), [&](const Block &b) { return b.id == ids.front(); });
        if (std::size_t(v.end() - it) < ids.size() ||
            !std::equal(ids.begin(), ids.end(), it, [](auto id, const Block &b) { return b.id == id; }))
            return -1;
        return int(it - v.begin());
    }

    void reset() {
        ids.clear();
        output_origin = 0;
        anchor = cursor = -1;
        visible(bar, false);
        mark_selection(pane);
    }

    int hit(double y) const {
        int i = 0;
        for (auto *card = gtk_widget_get_first_child(pane->list); card;
             card = gtk_widget_get_next_sibling(card), ++i) {
            graphene_rect_t rect;
            if (gtk_widget_compute_bounds(card, pane->feed, &rect) &&
                y <= rect.origin.y + rect.size.height + gtk_box_get_spacing(GTK_BOX(pane->list)) / 2.)
                return i;
        }
        return i - 1;
    }

    static void begin(GtkGestureDrag *gesture, double x, double y, CardRange *r) {
        if (r->owner.expired())
            return;
        if (r->output_origin)
            r->reset();
        auto *p = r->pane;
        auto *target = gtk_widget_pick(p->feed, x, y, GTK_PICK_DEFAULT);
        for (auto *w = target; w && w != p->feed; w = gtk_widget_get_parent(w)) {
            if (GTK_IS_LABEL(w) && gtk_label_get_selectable(GTK_LABEL(w))) {
                // GtkLabel claims its own gesture. Remember the press without
                // intercepting any of its native character/word selection.
                auto *event = gtk_event_controller_get_current_event(GTK_EVENT_CONTROLLER(gesture));
                int at = r->hit(y);
                if (event && gdk_event_get_event_type(event) == GDK_BUTTON_PRESS && at >= 0 &&
                    at < int(p->blocks.size()))
                    r->output_origin = p->blocks[at].id;
                gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_DENIED);
                return;
            }
            if (GTK_IS_EDITABLE(w) || gtk_widget_has_css_class(w, "block-filter") || GTK_IS_SCROLLBAR(w) ||
                (GTK_IS_BUTTON(w) && !gtk_widget_has_css_class(w, "command-header"))) {
                gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_DENIED);
                return;
            }
        }
        r->start_y = y;
        r->anchor = r->cursor = r->hit(y);
    }

    // Legacy events are in surface coordinates. A move over another pane,
    // the prompt or a gap between cards is not a new selection endpoint.
    int output_hit(GdkEvent *event) const {
        auto *native = gtk_widget_get_native(pane->feed);
        double x, y, dx, dy;
        if (!native || gtk_native_get_surface(native) != gdk_event_get_surface(event) ||
            !gdk_event_get_position(event, &x, &y))
            return -1;
        gtk_native_get_surface_transform(native, &dx, &dy);
        graphene_point_t point{float(x - dx), float(y - dy)}, local;
        if (!gtk_widget_compute_point(GTK_WIDGET(native), pane->feed, &point, &local))
            return -1;
        auto *target = gtk_widget_pick(pane->feed, local.x, local.y, GTK_PICK_DEFAULT);
        return target && gtk_widget_is_ancestor(target, pane->list) ? hit(local.y) : -1;
    }

    // Capture motion independently of GTK's gesture arbitration. After a
    // crossing, keep just one whole-card range, even if the drag reverses.
    // Forward release normally, including when a native gesture never crossed.
    static gboolean output_event(GtkEventControllerLegacy *, GdkEvent *event, CardRange *r) {
        if (!r->output_origin || r->owner.expired())
            return false;
        auto type = gdk_event_get_event_type(event);
        if (type == GDK_GRAB_BROKEN) {
            r->reset();
            return false;
        }
        bool release = type == GDK_BUTTON_RELEASE && gdk_button_event_get_button(event) == GDK_BUTTON_PRIMARY;
        if (!release &&
            (type != GDK_MOTION_NOTIFY || !(gdk_event_get_modifier_state(event) & GDK_BUTTON1_MASK)))
            return false;
        auto *p = r->pane;
        int origin = block_menu::retained(p->blocks, r->output_origin);
        if (origin < 0 || (r->anchor >= 0 && r->anchor != origin) || p->running) {
            r->reset();
            return false;
        }
        int at = r->output_hit(event);
        if (at >= 0 && at < int(p->blocks.size())) {
            if (r->anchor < 0 && at != origin) {
                auto *focus = gtk_root_get_focus(gtk_widget_get_root(p->feed));
                if (GTK_IS_LABEL(focus) && gtk_widget_is_ancestor(focus, p->list)) {
                    gtk_widget_grab_focus(p->term->widget());
                    // Retire the label's active drag as a whole. Clearing
                    // just its selection can leave the next drag without
                    // focus after a tab switch interrupts the release.
                    gtk_label_set_selectable(GTK_LABEL(focus), false);
                    gtk_label_set_selectable(GTK_LABEL(focus), true);
                }
                if (vte_terminal_get_has_selection(p->term->vte))
                    vte_terminal_unselect_all(p->term->vte);
                r->anchor = r->cursor = origin;
            }
            if (r->anchor >= 0 && at != r->cursor) {
                r->cursor = at;
                r->select(origin, at);
            }
        }
        if (!release)
            return r->anchor >= 0;
        r->output_origin = 0;
        if (r->anchor < 0) {
            // Keep the selection bar in place until the native drag is over:
            // hiding it at press time would move the text under the pointer.
            if (p->index >= 0 || !r->ids.empty()) {
                p->index = -1;
                r->reset();
                update_info(p);
            }
        } else
            r->finish();
        return false;
    }

    static void update(GtkGestureDrag *gesture, double, double dy, CardRange *r) {
        if (r->owner.expired() || r->anchor < 0)
            return;
        int end = r->hit(r->start_y + dy);
        auto *p = r->pane;
        if (end < 0 || end == r->cursor || std::max(end, r->anchor) >= int(p->blocks.size()))
            return;
        gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
        r->cursor = end;
        r->select(r->anchor, end);
    }

    void select(int from, int to) {
        auto *p = pane;
        forget_review(p);
        auto [first, last] = std::minmax(from, to);
        ids.clear();
        int i = 0;
        for (auto *card = gtk_widget_get_first_child(p->list); card;
             card = gtk_widget_get_next_sibling(card), ++i) {
            if (i >= first && i <= last) {
                gtk_widget_add_css_class(card, "selected");
                ids.push_back(p->blocks[i].id);
            } else
                gtk_widget_remove_css_class(card, "selected");
        }
    }

    static void end(GtkGestureDrag *, double, double, CardRange *r) {
        if (!r->owner.expired() && !r->output_origin && r->anchor >= 0)
            r->finish();
    }

    void finish() {
        int endpoint = cursor;
        anchor = cursor = -1;
        int first = start();
        if (first < 0)
            return reset();
        int last = first + int(ids.size()) - 1;
        if (endpoint == first || endpoint == last)
            pane->index = endpoint;
        if (ids.size() == 1) {
            reset();
            update_info(pane);
        } else
            show();
    }

    void show() {
        gtk_label_set_text(GTK_LABEL(count), (to_string(ids.size()) + " selected").c_str());
        visible(bar, true);
        update_info(pane);
    }

    void attach() {
        connect(pane->feed, "unmap", [this] {
            if (output_origin && !owner.expired())
                reset();
        });
        // A stack transition may keep the old feed mapped until well after
        // focus has moved to another tab. Retire the drag before its release.
        auto *focus = gtk_event_controller_focus_new();
        g_signal_connect(focus, "leave", G_CALLBACK(+[](GtkEventControllerFocus *, CardRange *r) {
                             if (r->output_origin && !r->owner.expired())
                                 r->reset();
                         }),
                         this);
        gtk_widget_add_controller(pane->root, focus);
        auto *events = gtk_event_controller_legacy_new();
        gtk_event_controller_set_propagation_phase(events, GTK_PHASE_CAPTURE);
        g_signal_connect(events, "event", G_CALLBACK(output_event), this);
        gtk_widget_add_controller(pane->feed, events);
        auto *drag = gtk_gesture_drag_new();
        gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(drag), GTK_PHASE_CAPTURE);
        g_signal_connect(drag, "drag-begin", G_CALLBACK(begin), this);
        g_signal_connect(drag, "drag-update", G_CALLBACK(update), this);
        g_signal_connect(drag, "drag-end", G_CALLBACK(end), this);
        gtk_widget_add_controller(pane->feed, GTK_EVENT_CONTROLLER(drag));
    }
};

CardRange *range(Pane *p) {
    return static_cast<CardRange *>(g_object_get_data(G_OBJECT(p->root), "temper-card-range"));
}

ReviewIds picks(Pane *p) {
    if (auto *ids = remembered(p))
        return *ids;
    if (auto *r = range(p); r && !r->ids.empty())
        return r->ids;
    if (p->index >= 0 && p->index < int(p->blocks.size()))
        return {p->blocks[p->index].id};
    return {};
}

void jump(Pane *p) {
    auto *a = scroll_offset(p);
    if (!a)
        return;
    if (p->index < 0) {
        gtk_adjustment_set_value(a, gtk_adjustment_get_upper(a));
    } else if (cards(p)) {
        auto *w = gtk_widget_get_first_child(p->list);
        for (int i = 0; w && i < p->index; ++i)
            w = gtk_widget_get_next_sibling(w);
        graphene_rect_t bounds;
        if (w && gtk_widget_compute_bounds(w, p->list, &bounds))
            gtk_adjustment_set_value(a, bounds.origin.y);
    } else if (p->index < int(p->rows.size()) && p->rows[p->index] >= 1 &&
               p->term->row_current(p->blocks[p->index].id)) {
        gtk_adjustment_set_value(a, p->rows[p->index] - 1);
    }
}

} // namespace

ReviewIds block_menu::range_ids(Pane *p, std::uint64_t member) {
    // A checked set in Review can differ from the visible keyboard or pointer
    // selection. Only the latter owns the card menu's range actions.
    auto *r = range(p);
    if (!r || r->anchor >= 0 || r->ids.size() < 2 || r->start() < 0 ||
        std::ranges::find(r->ids, member) == r->ids.end())
        return {};
    return r->ids;
}

ReviewIds block_menu::deletion_targets(const std::vector<Block> &records, int active, const ReviewIds &range,
                                       std::uint64_t clicked) {
    if (clicked && retained(records, clicked) < 0)
        return {};
    if (range.empty()) {
        if (clicked)
            return {clicked};
        if (active < 0 || active >= int(records.size()) || retained(records, records[active].id) != active)
            return {};
        return {records[active].id};
    }
    // A stale range must never silently turn into a single-card deletion.
    auto items = resolve_selection(&records, range);
    if (items.size() < 2 || !range.front())
        return {};
    auto first = items.front() - records.data();
    if (active != first && active != first + int(items.size()) - 1)
        return {};
    for (size_t i = 0; i < items.size(); ++i)
        if (!range[i] || items[i] != items.front() + i || items[i]->id != range[i])
            return {};
    if (clicked && std::ranges::find(range, clicked) == range.end())
        return {clicked};
    return range;
}

ReviewIds block_menu::deletion_targets(Pane *p, std::uint64_t clicked) {
    if (!p || !cards(p) || p->running || p->external || !p->term->alive() || p->term->busy() ||
        !gtk_widget_get_mapped(p->feed))
        return {};
    auto *r = range(p);
    if (!r || r->anchor >= 0)
        return {};
    if (!clicked) {
        // A hidden or scrolled-away highlight must not steal Delete from VTE.
        if (p->index < 0 || vte_terminal_get_has_selection(p->term->vte))
            return {};
        auto *card = gtk_widget_get_first_child(p->list);
        for (int i = 0; card && i < p->index; ++i)
            card = gtk_widget_get_next_sibling(card);
        graphene_rect_t bounds;
        if (!card || !gtk_widget_get_mapped(card) || !gtk_widget_has_css_class(card, "selected") ||
            !gtk_widget_compute_bounds(card, p->feed, &bounds) || bounds.origin.y + bounds.size.height <= 0 ||
            bounds.origin.y >= gtk_widget_get_height(p->feed))
            return {};
    }
    return deletion_targets(p->blocks, p->index, r->ids, clicked);
}

ReviewIds selected_block_ids(Pane *p) {
    if (!p)
        return {};
    ReviewIds ordered;
    for (auto *block : resolve_selection(&p->blocks, picks(p)))
        ordered.push_back(block->id);
    return ordered;
}

void clear_block_selection(Pane *p) {
    if (!p)
        return;
    forget_review(p);
    p->index = -1;
    if (auto *r = range(p))
        r->reset();
    else
        mark_selection(p);
    update_info(p);
}

void Window::complete(Pane *p, Block b, long first) {
    if (!has(p))
        return;
    p->running = p->term->busy();
    b.private_record |= p->tab->privacy;
    eva_command_finished(workspace, p->term->widget(), b.id, b.status,
                         !closing && !launch.safe && cfg.eva_companion_enabled && cfg.ai_enabled &&
                             !p->external && !b.private_record);
    if (b.command.empty()) {
        layout(p);
        return;
    }
    const bool follow = !reading(p) && (!range(p) || range(p)->ids.empty());
    if (!follow)
        ++p->unread;
    else
        p->unread = 0;
    if (cfg.command_history_enabled && !launch.safe && !b.private_record)
        History(cfg.command_history_path).append(b);
    if (cfg.notify_long_blocks && b.duration_ms >= cfg.notify_long_block_threshold_ms &&
        (!gtk_window_is_active(win) || active() != p) && !launch.safe &&
        g_application_get_dbus_connection(G_APPLICATION(app))) {
        auto *n = g_notification_new("Temper · Command finished");
        auto message = outcome(b) + "   ·   " + duration(b);
        g_notification_set_body(n, message.c_str());
        g_application_send_notification(G_APPLICATION(app), nullptr, n);
        g_object_unref(n);
    }

    g_object_set_data(G_OBJECT(p->root), "temper-last-clear", nullptr);
    if (!b.private_record)
        phone_completed(win, p->term.get(), b);
    p->blocks.push_back(std::move(b));
    p->rows.push_back(first);
    bool remove = trim(p, std::clamp(cfg.max_visible_blocks, 1, 1024));
    if (cards(p)) {
        place_card(p);
        // A cd may already have changed the live CWD. Resolve the recorded
        // starting directory once, never the footer or a later prompt.
        const auto &record = p->blocks.back();
        if (!launch.safe && !p->external && !record.private_record && record.id)
            request_card_branch(
                G_OBJECT(p->root), record.cwd,
                [this, p, weak = std::weak_ptr(p->term), id = record.id, cwd = record.cwd](string name) {
                    auto owner = weak.lock();
                    if (!owner || !has(p) || p->term != owner || p->tab->privacy || p->external ||
                        !cards(p) || !gtk_widget_get_root(p->root))
                        return;
                    int index = block_menu::retained(p->blocks, id);
                    if (index < 0)
                        return;
                    auto &target = p->blocks[index];
                    if (target.private_record || !target.branch.empty() || target.cwd != cwd)
                        return;
                    auto *card = gtk_widget_get_first_child(p->list);
                    for (int i = 0; card && i < index; ++i)
                        card = gtk_widget_get_next_sibling(card);
                    if (card) {
                        target.branch = std::move(name);
                        show_branch(card, target, false);
                    }
                });
    }
    layout(p);
    if (cards(p) && (follow || (remove && p->index >= 0))) {
        // GTK must allocate the new card before the upper scroll bound changes.
        later(
            [this, p, expected = p->index, weak = std::weak_ptr(p->term)] {
                auto owner = weak.lock();
                if (owner && has(p) && p->term == owner && p->index == expected) {
                    jump(p);
                    update_info(p);
                }
            },
            45);
    }
    if (active() == p)
        status_line();
}

void Window::jump_block(std::string filter, int delta) {
    auto *p = active();
    if (!p || p->blocks.empty())
        return notify("No finished commands in this pane");
    const int n = int(p->blocks.size());
    if (filter == "toggle") {
        const int i = p->index < 0 ? n - 1 : p->index;
        return notify(toggle_pin(p, i) ? "Command pinned" : "Command unpinned");
    }
    const int step = delta < 0 ? -1 : 1;
    const int first = delta == 0 ? 0 : p->index < 0 ? (step < 0 ? n - 1 : 0) : p->index + step;
    for (int offset = 0; offset < n; ++offset) {
        const int i = (first + step * offset + n) % n;
        const auto &b = p->blocks[i];
        if ((filter == "failed" && is_failure(b.status)) || (filter == "slow" && b.duration_ms >= 1000) ||
            (filter == "pinned" && b.pinned))
            return navigate(p, i);
    }
    notify("No " + filter + " commands in this pane");
}

void Window::navigate(Pane *p, int index, bool keep_review) {
    if (!has(p))
        return;
    focus(p);
    if (!keep_review)
        forget_review(p);
    if (index < 0 || index >= int(p->blocks.size())) {
        p->index = -1;
        p->unread = 0;
    } else {
        p->index = index;
        if (!cards(p) && (!p->term->row_current(p->blocks[index].id) || p->rows[index] < 1 ||
                          p->rows[index] - 1 < gtk_adjustment_get_lower(scroll_offset(p))))
            notify("Position no longer available. Open Review for the snapshot.");
    }
    if (auto *r = range(p))
        r->reset();
    else
        mark_selection(p);
    jump(p);
    update_info(p);
}

void Window::extend_selection(Pane *p, int direction) {
    auto *r = range(p);
    if (!r || p->index < 0 || r->anchor >= 0)
        return;
    int anchor = p->index;
    if (!r->ids.empty()) {
        // Re-resolve the endpoints in case history was trimmed during selection.
        int first = r->start(), last = first + int(r->ids.size()) - 1;
        if (first < 0 || (p->index != first && p->index != last))
            return clear_block_selection(p);
        anchor = p->index == first ? last : first;
    }
    int cursor = std::clamp(p->index + direction, 0, int(p->blocks.size()) - 1);
    if (cursor == anchor)
        return navigate(p, anchor);
    p->index = cursor;
    r->select(anchor, cursor);
    r->show();
    jump(p);
}

void Window::copy_selected(bool output_only) {
    auto *p = active();
    auto *widget = gtk_window_get_focus(win);
    if (widget && GTK_IS_LABEL(widget) && gtk_widget_is_ancestor(widget, p->list) &&
        gtk_widget_get_mapped(widget)) {
        int start, end;
        if (gtk_label_get_selection_bounds(GTK_LABEL(widget), &start, &end)) {
            auto *text = gtk_label_get_text(GTK_LABEL(widget));
            return copy(p->root, take(g_utf8_substring(text, start, end)));
        }
    }
    if (vte_terminal_get_has_selection(p->term->vte))
        return vte_terminal_copy_clipboard_format(p->term->vte, VTE_FORMAT_TEXT);
    if (!cards(p) && !output_only)
        return;
    int first = p->index;
    size_t count = 1;
    if (auto *r = range(p); r && !r->ids.empty()) {
        first = r->start();
        count = r->ids.size();
    }
    if (first < 0 || size_t(first) + count > p->blocks.size())
        return notify("Select a command with retained output");
    auto text = card_transcript(std::span(p->blocks).subspan(first, count), output_only);
    if (!text)
        return notify("A snapshot is missing. Clipboard unchanged.");
    copy(p->root, *text);
}

void Window::reinput_selected() {
    auto *p = active();
    if (auto *r = range(p); r && !r->ids.empty())
        return notify("Choose one command to insert, or use Review for multiple commands");
    insert_record(p, p->index);
}

void Window::insert_record(Pane *p, int index) {
    if (!has(p) || index < 0 || index >= int(p->blocks.size()) || p->external || !p->term->alive() ||
        p->running || p->term->busy() || !block_menu::usable(p->blocks[index].command))
        return notify("Select a single-line command in an idle pane");
    auto command = p->blocks[index].command;
    navigate(p, -1);
    p->term->paste(command);
}

void Window::browse(Pane *p, int selected) {
    if (!has(p))
        return;
    if (p->blocks.empty()) {
        notify("No finished commands in this pane");
        return;
    }
    if (p->tab->privacy)
        forget_review(p);
    ReviewIds ids;
    if (selected == -2) {
        if (p->blocks.size() > 64)
            return notify("Select up to 64 commands. Filter in Review or use Export session.");
        for (const auto &b : p->blocks)
            ids.push_back(b.id);
    } else if (selected == -3) {
        auto *r = range(p);
        if (!r || r->start() < 0)
            return notify("Selection no longer available");
        ids = r->ids;
    } else if (selected >= 0 && selected != p->index && selected < int(p->blocks.size()))
        ids = {p->blocks[selected].id};
    else
        ids = picks(p);

    review_records(p, std::move(ids), selected);
}

void Window::review_records(Pane *p, ReviewIds ids, int action) {
    const bool privacy = p->tab->privacy;
    auto weak = std::weak_ptr(p->term);
    auto source = [this, p, weak, privacy]() -> const std::vector<Block> * {
        auto owner = weak.lock();
        if (!owner || !has(p) || p->term != owner || p->tab->privacy != privacy)
            return nullptr;
        return &p->blocks;
    };
    auto remember = [source, p, privacy](ReviewIds chosen) {
        if (!privacy && source()) {
            g_object_set_data_full(G_OBJECT(p->root), review_key, new ReviewIds(std::move(chosen)),
                                   [](gpointer data) { delete static_cast<ReviewIds *>(data); });
            update_info(p);
        }
    };
    auto paste = [this, p, source](string command) {
        if (!source() || active() != p || p->external || p->running || !p->term->alive() || p->term->busy() ||
            !block_menu::usable(command)) {
            notify("Return to an idle shell to reinput a command");
            return;
        }
        navigate(p, -1);
        p->term->paste(command);
    };
    review(win,
           {source, remember, paste, [this](string message) { notify(std::move(message)); },
            shortcuts.contains({GDK_KEY_r, GDK_ALT_MASK}), shortcuts.contains({GDK_KEY_b, GDK_ALT_MASK}),
            privacy},
           std::move(ids), action);
}

void apply_block_density(GtkWidget *list, bool compact) {
    if (gtk_widget_has_css_class(list, "block-compact") == compact)
        return;
    anchor_cards(list);
    if (compact)
        gtk_widget_add_css_class(list, "block-compact");
    else
        gtk_widget_remove_css_class(list, "block-compact");
    ui::pad(list, compact ? 6 : 10);
    gtk_box_set_spacing(GTK_BOX(list), compact ? 4 : 8);
    for (auto *card = gtk_widget_get_first_child(list); card; card = gtk_widget_get_next_sibling(card)) {
        gtk_box_set_spacing(GTK_BOX(card), card_gap(compact));
        gtk_box_set_spacing(GTK_BOX(gtk_widget_get_first_child(card)), card_gap(compact));
    }
}

void Window::place_card(Pane *p) {
    const auto &b = p->blocks.back();
    const bool chat = p->mode == "chat";
    auto *card = add(p->list, styled(column(card_gap(cfg.block_compact)), "card"));
    auto *head = add(card, row(card_gap(cfg.block_compact)));
    setup_block_menu(p, card);
    // Resolve IDs on demand because retention may renumber the list.
    auto find = [this, p, id = b.id, weak = std::weak_ptr(p->term)]() -> int {
        auto owner = weak.lock();
        if (!owner || !has(p) || p->term != owner)
            return -1;
        auto it =
            std::find_if(p->blocks.begin(), p->blocks.end(), [id](const Block &x) { return x.id == id; });
        return it == p->blocks.end() ? -1 : int(it - p->blocks.begin());
    };
    auto *pin = add(head, icon("non-starred-symbolic", "Pin command", [this, p, find] {
                        if (int i = find(); i >= 0) {
                            focus(p);
                            toggle_pin(p, i);
                        }
                    }));
    g_object_set_data(G_OBJECT(card), "temper-pin", pin);
    show_pin(pin, b.pinned);
    auto *title = add(head, expand(styled(button(
                                              "",
                                              [this, p, find] {
                                                  if (int i = find(); i >= 0)
                                                      navigate(p, i);
                                              },
                                              "Select command"),
                                          chat ? "bubble" : "flat")));
    styled(title, "command-header");
    gtk_widget_set_tooltip_text(title, "Select command or drag across cards");
    auto *text = label(b.command, "monospace");
    gtk_label_set_single_line_mode(GTK_LABEL(text), true);
    gtk_label_set_xalign(GTK_LABEL(text), chat ? 1.f : 0.f);
    gtk_button_set_child(GTK_BUTTON(title), text);
    auto *branch = add(head, label("", "caption"));
    gtk_label_set_single_line_mode(GTK_LABEL(branch), true);
    gtk_label_set_max_width_chars(GTK_LABEL(branch), 14);
    g_object_set_data(G_OBJECT(card), branch_key, branch);
    show_branch(card, b, p->tab->privacy);
    add(head, styled(label(outcome(b), b.status == 0          ? "good"
                                       : is_failure(b.status) ? "bad"
                                                              : "muted"),
                     "caption"));
    add(head, label(duration(b), "caption"));
    add(head, icon("edit-copy-symbolic", "Copy command", [this, p, find] {
            if (int i = find(); i >= 0)
                copy(p->root, p->blocks[i].command);
        }));
    add(head, icon("edit-redo-symbolic", "Reinput without executing", [this, p, find] {
            if (int i = find(); i >= 0)
                insert_record(p, i);
        }));
    add(head, icon("document-open-symbolic", "Review, compare and export", [this, p, find] {
            if (int i = find(); i >= 0) {
                focus(p);
                const auto *ids = remembered(p);
                if (ids && std::ranges::find(*ids, p->blocks[i].id) != ids->end())
                    return browse(p, -1);
                forget_review(p);
                browse(p, i);
            }
        }));
    if (b.output.empty() && b.output_available)
        return;
    if (b.output_available) {
        add(head, icon("edit-paste-symbolic", "Copy output", [p, find] {
                if (int i = find(); i >= 0)
                    copy(p->root, p->blocks[i].output);
            }));
    }
    auto text_preview = b.output_available ? block_preview(b.output) : "No output snapshot available";
    auto *out = add(card, styled(label(text_preview, b.output_available ? "monospace" : "muted"), "caption"));
    gtk_label_set_ellipsize(GTK_LABEL(out), PANGO_ELLIPSIZE_NONE);
    gtk_label_set_wrap(GTK_LABEL(out), true);
    gtk_label_set_wrap_mode(GTK_LABEL(out), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_selectable(GTK_LABEL(out), true);
    gtk_label_set_max_width_chars(GTK_LABEL(out), 120);
    add(head, icon("view-more-symbolic", "Collapse or expand output",
                   [out] { visible(out, !gtk_widget_get_visible(out)); }));
}

void Window::layout(Pane *p) {
    if (p->blocks.empty() || p->tab->privacy)
        forget_review(p);
    if (cards(p) && !range(p)) {
        apply_block_density(p->list, cfg.block_compact);
        auto *r = new CardRange(p);
        g_object_set_data_full(G_OBJECT(p->root), "temper-card-range", r,
                               [](gpointer data) { delete static_cast<CardRange *>(data); });
        add(r->bar, button("Copy selection", [this, p, r] {
                if (r->owner.expired() || !has(p))
                    return;
                int first = r->start();
                if (first < 0)
                    return notify("Selection no longer available");
                auto text = card_transcript(std::span(p->blocks).subspan(first, r->ids.size()));
                if (!text)
                    return notify("A snapshot is missing. Clipboard unchanged.");
                copy(p->root, *text);
                notify("Copied " + to_string(r->ids.size()) + " commands and retained output");
            }));
        add(r->bar, button("Review selection", [this, p, r] {
                if (r->owner.expired() || !has(p))
                    return;
                focus(p, false);
                browse(p, -3);
            }));
        add(r->bar, icon("window-close-symbolic", "Clear selection", [r] {
                forget_review(r->pane);
                r->reset();
                update_info(r->pane);
            }));
        r->attach();
    }
    if (auto *r = range(p); r && !r->ids.empty()) {
        if (r->start() < 0)
            r->reset();
        else if (r->anchor < 0)
            visible(r->bar, !p->running);
    }
    // Follow native wheel and scrollbar movement as well as commands.
    if (auto *a = scroll_offset(p); a && !g_object_get_data(G_OBJECT(a), "temper-reading")) {
        g_object_set_data(G_OBJECT(a), "temper-reading", GINT_TO_POINTER(1));
        auto *listener = new Action([this, p, weak = std::weak_ptr(p->term)] {
            auto owner = weak.lock();
            if (!owner || !has(p) || p->term != owner)
                return;
            if (!reading(p))
                p->unread = 0;
            update_info(p);
        });
        g_signal_connect_data(
            a, "value-changed",
            G_CALLBACK(+[](GtkAdjustment *, gpointer data) { (*static_cast<Action *>(data))(); }), listener,
            [](gpointer data, GClosure *) { delete static_cast<Action *>(data); }, G_CONNECT_DEFAULT);
    }
    const bool show_cards = cards(p) && !p->blocks.empty() && !p->running;
    visible(p->nav, p->mode != "shell");
    const bool was_visible = gtk_widget_get_visible(p->feed);
    visible(p->feed, show_cards);
    if (show_cards) {
        auto *divider = GTK_PANED(p->divider);
        gtk_paned_set_resize_start_child(divider, true);
        gtk_paned_set_resize_end_child(divider, false);
        int height = gtk_widget_get_height(p->divider);
        if (height > 0 && !was_visible && p->blocks.size() == 1) {
            int dock = std::max(70L, 4 * vte_terminal_get_char_height(p->term->vte) + 12);
            gtk_paned_set_position(divider, std::max(height / 2, height - dock));
        }
    }
    update_info(p);
}
} // namespace temper
