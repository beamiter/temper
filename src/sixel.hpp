#pragma once
#include "media_parser.hpp"
#include <optional>
#include <string_view>

namespace temper {
// One complete 7-bit SIXEL DCS, including its introducer and terminator.
std::optional<MediaEvent> decode_sixel(std::string_view sequence);
} // namespace temper
