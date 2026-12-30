#pragma once
#include <charconv>
#include <optional>
#include <string_view>

namespace temper::vim {
struct Position {
    int line = 0, column = 0;
    unsigned ticket = 0;
};

// Vim's col() and cursor() use one-based UTF-8 byte offsets.
inline std::optional<Position> parse_position(std::string_view text) {
    auto positive = [](std::string_view s, int &value) {
        constexpr auto spaces = " \t\v\f";
        auto begin = s.find_first_not_of(spaces);
        if (begin == std::string_view::npos)
            return false;
        auto *end = s.data() + s.find_last_not_of(spaces) + 1;
        auto result = std::from_chars(s.data() + begin, end, value);
        return result.ec == std::errc() && result.ptr == end && value > 0;
    };
    Position pos{1, 1};
    auto colon = text.find(':');
    if (!positive(text.substr(0, colon), pos.line) ||
        (colon != std::string_view::npos && !positive(text.substr(colon + 1), pos.column)))
        return std::nullopt;
    return pos;
}
} // namespace temper::vim
