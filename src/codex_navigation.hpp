#pragma once
#include "codex.hpp"
#include <optional>

namespace temper::codex {
// Positions are valid only inside a single loaded snapshot. Explicit choices
// are matched by file, turn, item and reported location on a refresh.
struct Navigation {
    Conversation chat;
    Index index;
    std::vector<std::optional<std::size_t>> choices;
    std::vector<std::size_t> changed, latest;
    std::vector<bool> reviewed;
    static constexpr std::size_t none = SIZE_MAX;
    std::size_t file = none, message = none;

    bool replace(Conversation chat, Index index);
    void select(std::size_t file, std::optional<std::size_t> pin = std::nullopt);
    bool follow();
    bool move(int direction);
    std::size_t position(std::size_t file) const;
    const Mention &current() const;
    std::vector<std::size_t> related(std::size_t message) const;
    void open_from_message(std::size_t file);
    bool toggle_review(std::size_t file);
    std::size_t next_pending(std::size_t from) const;
    std::string checklist() const;
    std::vector<std::size_t> filter(bool files, const std::string &text, bool changes_only, bool last_turn,
                                    bool pending = false) const;
};
} // namespace temper::codex
