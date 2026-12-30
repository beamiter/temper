#pragma once

#include "history.hpp"
#include <functional>
#include <span>

namespace temper {
struct Pane;
namespace block_menu {
// Read VTE rows [begin, end), including their actual line terminators.
using ReadRows = std::function<std::string(long begin, long end)>;
bool usable(std::string_view command);
int retained(std::span<const Block> records, std::uint64_t id);
// Return the retained record shown at a verified absolute VTE row.
int verified_row(Pane *pane, long row);
int locate(std::span<const Block> records, std::span<const long> starts, long row, long lower, long prompt,
           const ReadRows &read);
std::vector<std::uint64_t> range_ids(Pane *p, std::uint64_t member);
// Delete uses the visible card selection or the explicitly clicked card.
// Checkmarks in Review belong to a separate set.
std::vector<std::uint64_t> deletion_targets(const std::vector<Block> &records, int active,
                                            const std::vector<std::uint64_t> &range,
                                            std::uint64_t clicked = 0);
std::vector<std::uint64_t> deletion_targets(Pane *p, std::uint64_t clicked = 0);
bool remove_records(Pane *p, const std::vector<std::uint64_t> &ids);
inline constexpr auto undo_hint = "Cleared from this pane · Undo clear is available until the next command";
} // namespace block_menu
} // namespace temper
