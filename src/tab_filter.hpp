#pragma once

#include <string>
#include <string_view>

namespace temper {

struct TabInfo {
    std::string title;
    int panes = 1; // Count all panes, including those hidden by zoom.
    bool pinned = false;
    bool marked = false;
    bool split = false;
    bool private_title = false;
    bool active = false;
};

// Navigation ignores the active state, but still rejects malformed filters.
bool match_tab(const TabInfo &tab, std::string_view query, bool ignore_current = false);

} // namespace temper
