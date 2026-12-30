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
    bool privacy{};
};
ReviewIds record_ids(Pane *pane) {
    ReviewIds ids;
    ids.reserve(pane->blocks.size());
    for (const auto &b : pane->blocks)
        ids.push_back(b.id);
    return ids;
}
} // namespace

void Window::edit_blocks(const string &action) {
    auto *p = active();
    if (!p || closing)
        return;
    bool cards = p->mode == "block" || p->mode == "chat";
    auto *owner = G_OBJECT(p->root);
    if (action == "undo_clear_blocks") {
        unique_ptr<Removed> undo(static_cast<Removed *>(g_object_steal_data(owner, undo_key)));
        if (!undo || undo->privacy != current->privacy || record_ids(p) != undo->remaining)
            return notify("No recent clear to undo in this pane");
        clear_block_selection(p);
        clear(p->list);
        p->blocks.clear();
        p->rows = move(undo->rows);
        for (auto &record : undo->blocks) {
            p->blocks.push_back(move(record));
            if (cards)
                place_card(p);
        }
        layout(p);
        navigate(p, -1);
        return;
    }
    if (p->blocks.empty())
        return notify("No finished commands in this pane");
    auto ids = selected_block_ids(p);
    unordered_set<uint64_t> selected(ids.begin(), ids.end());
    bool all = action == "clear_blocks" || action == "collapse_all_blocks" || action == "expand_all_blocks";
    if (!all && selected.empty())
        return notify("Select a command or check records in Review");
    if (action == "clear_blocks" || action == "delete_selected_blocks") {
        if (p->blocks.size() != p->rows.size())
            return;
        clear_block_selection(p);
        // A single undo record belongs to this pane. It never resurrects
        // evicted history after another command has finished.
        auto undo = make_unique<Removed>();
        undo->privacy = current->privacy;
        undo->blocks = move(p->blocks);
        undo->rows = move(p->rows);
        p->blocks.clear();
        p->rows.clear();
        clear(p->list);
        if (!all) {
            for (size_t i = 0; i < undo->blocks.size(); ++i) {
                const auto &b = undo->blocks[i];
                if (selected.contains(b.id))
                    continue;
                p->blocks.push_back(b);
                p->rows.push_back(undo->rows[i]);
                if (cards)
                    place_card(p);
            }
        }
        p->unread = 0;
        undo->remaining = record_ids(p);
        g_object_set_data_full(owner, undo_key, undo.release(),
                               [](gpointer ptr) { delete static_cast<Removed *>(ptr); });
        layout(p);
        notify("Cleared from this pane · Undo clear is available until the next command");
        return;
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
