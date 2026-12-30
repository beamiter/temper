#include "block_filter.hpp"
#include "block_menu.hpp"
#include "review.hpp"
#include "window.hpp"
#include <algorithm>
#include <unordered_set>

namespace temper {
namespace {
using namespace std;
using namespace ui;
constexpr auto undo_key = "temper-last-clear";
struct Removed {
    vector<Block> blocks;
    vector<long> rows;
    ReviewIds remaining;
    unordered_set<uint64_t> collapsed;
    map<uint64_t, BlockFilterState> filters;
    bool privacy{};
};
ReviewIds record_ids(Pane *pane) {
    ReviewIds ids;
    ids.reserve(pane->blocks.size());
    for (const auto &b : pane->blocks)
        ids.push_back(b.id);
    return ids;
}
void save_folds(Pane *p, Removed &undo) {
    auto *card = gtk_widget_get_first_child(p->list);
    for (auto &block : p->blocks) {
        if (!card)
            break;
        if (auto state = block_filter_state(card))
            undo.filters[block.id] = std::move(*state);
        else
            undo.filters.erase(block.id);
        auto *label = gtk_widget_get_last_child(card);
        if (label && GTK_IS_LABEL(label) && !gtk_widget_get_visible(label))
            undo.collapsed.insert(block.id);
        else
            undo.collapsed.erase(block.id);
        card = gtk_widget_get_next_sibling(card);
    }
}
} // namespace

bool block_menu::remove_records(Pane *p, const ReviewIds &ids) {
    if (!p || ids.empty() || p->blocks.size() != p->rows.size() || resolve_selection(&p->blocks, ids).empty())
        return false;
    unordered_set<uint64_t> selected(ids.begin(), ids.end());
    clear_block_selection(p);
    // One undo snapshot covers the entire removal. Keep surviving widgets
    // in place, including any open filters and their text selections.
    auto undo = make_unique<Removed>();
    undo->privacy = p->tab->privacy;
    save_folds(p, *undo);
    undo->blocks = move(p->blocks);
    undo->rows = move(p->rows);
    p->blocks.clear();
    p->rows.clear();
    auto *card = gtk_widget_get_first_child(p->list);
    for (size_t i = 0; i < undo->blocks.size(); ++i) {
        auto *next = card ? gtk_widget_get_next_sibling(card) : nullptr;
        const auto &b = undo->blocks[i];
        if (selected.contains(b.id)) {
            if (card)
                gtk_box_remove(GTK_BOX(p->list), card);
        } else {
            p->blocks.push_back(b);
            p->rows.push_back(undo->rows[i]);
        }
        card = next;
    }
    p->unread = 0;
    undo->remaining = record_ids(p);
    g_object_set_data_full(G_OBJECT(p->root), undo_key, undo.release(),
                           [](gpointer ptr) { delete static_cast<Removed *>(ptr); });
    return true;
}

void Window::edit_blocks(const string &action) {
    auto *p = active();
    if (!p || closing)
        return;
    bool cards = p->mode == "block" || p->mode == "chat";
    auto *owner = G_OBJECT(p->root);
    auto restore_card = [this, p, cards](const Removed &undo) {
        if (!cards)
            return;
        place_card(p);
        if (auto it = undo.filters.find(p->blocks.back().id); it != undo.filters.end())
            restore_block_filter(p, gtk_widget_get_last_child(p->list), it->second);
        if (undo.collapsed.contains(p->blocks.back().id)) {
            auto *output = gtk_widget_get_last_child(gtk_widget_get_last_child(p->list));
            if (output && GTK_IS_LABEL(output))
                visible(output, false);
        }
    };
    if (action == "undo_clear_blocks") {
        unique_ptr<Removed> undo(static_cast<Removed *>(g_object_steal_data(owner, undo_key)));
        if (!undo || undo->privacy != current->privacy || record_ids(p) != undo->remaining)
            return notify("No recent clear to undo in this pane");
        clear_block_selection(p);
        save_folds(p, *undo);
        // Surviving cards may have received their HEAD observation since
        // the snapshot. Keep it when rebuilding the list, without probing again.
        auto survivor = p->blocks.begin();
        for (auto &record : undo->blocks) {
            if (survivor != p->blocks.end() && record.id == survivor->id) {
                record.branch = std::move(survivor->branch);
                ++survivor;
            }
        }
        clear(p->list);
        p->blocks.clear();
        p->rows = move(undo->rows);
        for (auto &record : undo->blocks) {
            p->blocks.push_back(move(record));
            restore_card(*undo);
        }
        layout(p);
        navigate(p, -1);
        return;
    }
    if (p->blocks.empty())
        return notify("No finished commands in this pane");
    auto ids = selected_block_ids(p);
    if (action == "toggle_block_collapsed" && ids.empty())
        ids.push_back(p->blocks.back().id);
    unordered_set<uint64_t> selected(ids.begin(), ids.end());
    bool all = action == "clear_blocks" || action == "collapse_all_blocks" || action == "expand_all_blocks";
    if (!all && selected.empty())
        return notify("Select a command or check records in Review");
    if (action == "clear_blocks" || action == "delete_selected_blocks") {
        if (!block_menu::remove_records(p, all ? record_ids(p) : ids))
            return notify("Selection no longer available");
        layout(p);
        return notify(block_menu::undo_hint);
    }
    if (!cards)
        return notify("Output folding requires Block or Chat mode");
    auto *card = gtk_widget_get_first_child(p->list);
    for (const auto &b : p->blocks) {
        if (!card)
            break;
        if (all || selected.contains(b.id)) {
            auto *label = gtk_widget_get_last_child(card);
            if (label && GTK_IS_LABEL(label)) {
                bool open = action == "toggle_block_collapsed" ? !gtk_widget_get_visible(label)
                                                               : action.starts_with("expand_");
                visible(label, open);
            }
        }
        card = gtk_widget_get_next_sibling(card);
    }
}
} // namespace temper
