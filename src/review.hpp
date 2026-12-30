#pragma once
#include "history.hpp"
#include <functional>
#include <gtk/gtk.h>

namespace temper {
using Selection = std::vector<const Block *>;
using ReviewIds = std::vector<std::uint64_t>;
// Window::browse also accepts a single record index, -1 for Browse, -2 for
// Select all, and -3 for the explicit drag selection.
inline constexpr int review_compare = -4, review_markdown = -5, review_json = -6;
inline constexpr int review_session_markdown = -7, review_session_json = -8;
// Resolve the complete set in original order. A missing or ambiguous ID
// fails the whole operation, including when an old slot has been reused.
Selection resolve_selection(const std::vector<Block> *blocks, const ReviewIds &ids);
struct Pane;
ReviewIds selected_block_ids(Pane *p);
void clear_block_selection(Pane *p);

struct ReviewContext {
    // Re-resolve against the same pane on every action. nullptr means gone.
    std::function<const std::vector<Block> *()> source;
    std::function<void(ReviewIds)> remember;
    std::function<void(std::string)> paste, notify;
};

std::string compare_outputs(const Block &before, const Block &after);
std::string selected_document(const Selection &items, bool json);
GtkWindow *review(GtkWindow *parent, ReviewContext context, ReviewIds checked, int action = -1);
} // namespace temper
