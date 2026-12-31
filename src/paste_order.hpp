#pragma once
#include <algorithm>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>

namespace temper {
// An order belongs to one prompt only. A paste reserves its position at
// invocation, not when the clipboard owner happens to answer.
class PasteOrder {
    struct Step {
        std::size_t ticket;
        std::int64_t deadline;
        std::string text; // Empty until the corresponding read completes.
    };
    std::deque<Step> steps;
    std::size_t issued = 0, reading = 0, bytes = 0;
    bool enter = false;
    static constexpr std::size_t max_steps = 512, max_bytes = 4 * 1024 * 1024;

  public:
    static constexpr unsigned timeout_ms = 3000;
    bool empty() const { return steps.empty(); }
    bool sealed() const { return enter; }
    void submit() { enter = true; }
    bool expired(std::int64_t now) const {
        return std::ranges::any_of(
            steps, [now](const auto &step) { return step.text.empty() && step.deadline <= now; });
    }
    std::size_t reserve(std::int64_t now) {
        if (enter || reading >= 8 || steps.size() >= max_steps)
            return 0;
        ++reading;
        steps.push_back({++issued, now + timeout_ms * 1000, {}});
        return issued;
    }
    bool complete(std::size_t ticket, std::string text) {
        auto it = std::ranges::find(steps, ticket, &Step::ticket);
        if (!ticket || it == steps.end() || !it->text.empty() || text.empty() ||
            text.size() > max_bytes - bytes)
            return false;
        --reading;
        bytes += text.size();
        it->text = std::move(text);
        return true;
    }
    bool type(unsigned key) {
        if (enter || key < 0x20 || key > 0x7e || steps.size() >= max_steps || bytes >= max_bytes)
            return false;
        ++bytes;
        steps.push_back({0, 0, std::string(1, static_cast<char>(key))});
        return true;
    }
    std::optional<std::string> take() {
        if (steps.empty() || steps.front().text.empty())
            return {};
        bool typed = !steps.front().ticket;
        auto text = std::move(steps.front().text);
        steps.pop_front();
        // Preserve paste boundaries for independent multiline checks.
        while (typed && !steps.empty() && !steps.front().ticket) {
            text += steps.front().text;
            steps.pop_front();
        }
        bytes -= text.size();
        return text;
    }
};
} // namespace temper
