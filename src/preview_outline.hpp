#pragma once
#include <string>
#include <string_view>
#include <vector>

namespace temper::local {
struct OutlineItem {
    int line, level;
    std::string label;
    bool operator==(const OutlineItem &) const = default;
};

struct Outline {
    static constexpr size_t limit = 160;
    std::vector<OutlineItem> items;
    bool truncated = false;
};

// Extract navigation hints from a single approved preview snapshot. The path
// only selects a language. Source line numbers are one-based and never merged.
Outline preview_outline(std::string_view path, std::string_view source);
std::string_view preview_language_hint(std::string_view path);
bool preview_can_highlight(std::string_view text);
} // namespace temper::local
