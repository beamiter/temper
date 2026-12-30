#pragma once
#include <gtk/gtk.h>
#include <optional>
#include <string>
#include <string_view>

namespace temper {
struct Pane;

// Filter the retained transcript before applying the card's display limits.
std::string block_preview(std::string_view output, std::string_view query = {}, bool match_case = false,
                          bool invert = false);
bool toggle_block_filter(Pane *pane);

struct BlockFilterState {
    std::string query;
    bool match_case = false, invert = false, open = false;
};
std::optional<BlockFilterState> block_filter_state(GtkWidget *card);
// Called just after place_card(), for the block at the back of this pane.
void restore_block_filter(Pane *pane, GtkWidget *card, const BlockFilterState &state);
} // namespace temper
