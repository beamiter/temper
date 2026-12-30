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
int locate(std::span<const Block> records, std::span<const long> starts, long row, long lower, long prompt,
           const ReadRows &read);
std::vector<std::uint64_t> range_ids(Pane *p, std::uint64_t member);
} // namespace block_menu
} // namespace temper
