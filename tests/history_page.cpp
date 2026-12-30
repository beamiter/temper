#include "history_page.hpp"
#include <cassert>

using namespace std;
using namespace temper;

int main() {
    vector<Block> pane{{"build", "large output", "/first", 1},
                       {" hidden", "", "", 0},
                       {"token=value", "", "", 0},
                       {"build", "other", "/last", 0},
                       {"echo 中文", "example", "/sample", 1},
                       {"two\nlines", "", "", 0}};
    pane.push_back({"echo private", "", "/tmp", 0});
    pane.back().private_record = true;
    HistoryPage page(pane);
    pane.clear();
    auto first = page.matches("@", 0);
    assert(first.size() == 2 && first.front()->command == "echo 中文" && first.back()->cwd == "/last");
    assert(first.front()->output.empty() && !page.has_older() && !page.move(true));
    vector<Block> disk{{"build", "", "/on-disk", 1}};
    for (size_t i = 0; i < 240; ++i)
        disk.push_back({"pwd " + to_string(i), "", "/tmp", i % 2 ? 0 : 1});
    page.append(move(disk));
    auto rows = page.matches("@", 0);
    assert(first.front() == rows.front() && rows.size() == 120 && rows.back()->command == "pwd 117");
    assert(page.has_older() && page.move(true) && page.number() == 2);
    rows = page.matches("@", 0);
    assert(rows.size() == 120 && rows.front()->command == "pwd 118");
    assert(page.move(true) && page.number() == 3);
    rows = page.matches("@", 0);
    assert(rows.size() == 2 && !page.has_older() && rows.back()->command == "pwd 239");
    assert(page.move(false) && page.matches("@", 0).front()->command == "pwd 118");
    page.reset();
    assert(!page.move(false) && page.number() == 1);
    rows = page.matches("@exit:1", 0);
    assert(rows.size() == 120 && page.move(true));
    rows = page.matches("@exit:1", 0);
    assert(rows.size() == 1 && rows.front()->command == "pwd 238");
}
