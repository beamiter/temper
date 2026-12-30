#include "block_menu.hpp"
#include <cassert>

using namespace temper;

int main() {
    std::vector<Block> records(3);
    records[0].id = 7;
    records[0].command = "printf 'alpha\\nbeta\\n'";
    records[0].output = "alpha\nbeta\n";
    records[1].id = 22;
    records[1].command = "true";
    records[2].id = 10;
    records[2].command = "printf tail";
    records[2].output = "tail";
    using Ids = std::vector<std::uint64_t>;
    auto targets = [&](int active, const Ids &range = {}, std::uint64_t clicked = 0) {
        return block_menu::deletion_targets(records, active, range, clicked);
    };
    // No keyboard selection is distinct from a right-click on a card.
    assert(targets(-1).empty());
    assert(targets(-1, {}, 7) == Ids{7});
    assert(targets(2) == Ids{10});
    assert(targets(2, {}, 7) == Ids{7});
    Ids two{22, 10};
    assert(targets(2, two) == two && targets(1, two) == two);
    assert(targets(1, two, 10) == two);
    assert(targets(1, two, 7) == Ids{7});
    // Refuse lost records, reversed or noncontiguous ranges and stale edges.
    assert(targets(2, two, 999).empty() && targets(0, two).empty());
    assert(targets(1, {10, 22}).empty() && targets(0, {7, 10}).empty());
    assert(targets(0, {7, 999}, 7).empty() && targets(0, {7, 7}).empty());
    std::vector<long> starts{1, 4, 5};
    std::vector<std::string> rows{"test $ " + records[0].command + "\n",
                                  "alpha\n",
                                  "beta\n",
                                  "test $ true\n",
                                  "test $ printf tail\n",
                                  "tailtest $ next\n",
                                  "test $ "};
    auto read = [&](long begin, long end) {
        assert(begin >= 0 && end <= long(rows.size()) && begin < end);
        std::string result;
        for (; begin < end; ++begin)
            result += rows[begin];
        return result;
    };
    auto hit = [&](long row, long lower = 0) {
        return block_menu::locate(records, starts, row, lower, 6, read);
    };
    assert(hit(0) == 0 && hit(1) == 0 && hit(2) == 0);
    assert(hit(3) == 1 && hit(4) == 2);
    // The partial line doubles as another prompt. Neither it nor the live
    // prompt can safely be associated with the preceding command.
    assert(hit(5) == -1 && hit(6) == -1 && hit(-1) == -1);
    assert(hit(2, 1) == -1 && hit(3, 3) == 1);
    rows[3] = "test $ env true\n";
    assert(hit(3) == -1);
    rows[2] = "changed\n";
    assert(hit(0) == -1 && hit(1) == -1);
    rows[2] = "beta\n";
    starts[1] = 3;
    assert(hit(2) == -1);
    starts[1] = 4;
    records[0].output_truncated = true;
    assert(hit(1) == -1);
    records[0].output_truncated = false;
    records[0].output_available = false;
    assert(hit(0) == -1);
    records[0].output_available = true;
    records[1].id = 7;
    assert(targets(0).empty() && targets(-1, {}, 7).empty());
    assert(hit(1) == -1 && block_menu::retained(records, 7) == -1);
    records[1].id = 22;
    starts.pop_back();
    assert(hit(0) == -1);
    records.erase(records.begin());
    assert(block_menu::retained(records, 7) == -1 && block_menu::retained(records, 22) == 0);
    assert(block_menu::usable("echo hello"));
    assert(!block_menu::usable("echo hello\r") && !block_menu::usable("echo a\nb"));
    assert(!block_menu::usable("[command too long to report]"));
    assert(!block_menu::usable("(command capture unavailable)"));
}
