#pragma once
#include "bounded_json.hpp"

namespace temper::codex {
inline auto parse_codex_object(std::string_view raw) {
    try {
        return parse_bounded_object(raw);
    } catch (const std::runtime_error &) {
        throw std::runtime_error("Invalid or oversized Codex response.");
    }
}
} // namespace temper::codex
