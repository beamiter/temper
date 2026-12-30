#pragma once
#include "history.hpp"
#include <deque>

namespace temper {
// A palette snapshot never holds terminal output. Append the on-disk index
// behind current-pane commands, keeping already displayed rows stable.
struct HistoryPage {
    static constexpr size_t page_size = 120;
    explicit HistoryPage(const std::vector<Block> &pane);
    void append(std::vector<Block> persisted);
    std::vector<const Block *> matches(std::string_view query, int64_t now);
    bool move(bool older);
    void reset() {
        starts.resize(1);
        next = 0;
    }
    size_t number() const { return starts.size(); }
    bool has_older() const { return next != 0; }

  private:
    std::deque<Block> records;
    std::vector<size_t> starts{0};
    size_t next = 0;
};
} // namespace temper
