#include "tab_filter.hpp"

#include <iostream>
#include <string>

#define CHECK(expr)                                                                                          \
    do {                                                                                                     \
        if (!(expr)) {                                                                                       \
            std::cerr << __LINE__ << ": " #expr "\n";                                                        \
            return 1;                                                                                        \
        }                                                                                                    \
    } while (false)

int main() {
    using temper::match_tab;
    temper::TabInfo t{"SSH:work Build is:bad MÉTÉO", 2, true, false, true, false, false};
    CHECK(match_tab(t, " 状态：置顶　IS:Split -is:active 窗格数：2-4 -panes:3 -状态:私密  Build is:bad  "));
    CHECK(match_tab(t, "ssh:work"));
    CHECK(match_tab(t, "title:is:bad"));
    CHECK(match_tab(t, "标题：  météo"));
    CHECK(match_tab(t, "is:pinned -状态：标记 panes:2+ build"));
    CHECK(!match_tab(t, "is:current"));
    CHECK(match_tab(t, "is:current", true));
    CHECK(!match_tab(t, "is:current is:marked", true));
    CHECK(!match_tab(t, "is:active -is:current", true));
    CHECK(match_tab(t, ""));
    t.private_title = true;
    CHECK(match_tab(t, "状态：隐藏标题 Private"));
    CHECK(!match_tab(t, "is:private build"));
    t.private_title = false;
    for (const char *bad :
         {"is:", "is:pin", "title: ", "is:pinned -状态：置顶", "is:split\nTitle", "is:split\u202e", "\xff"})
        CHECK(!match_tab(t, bad));
    CHECK(!match_tab(t, std::string(4097, ' ')));
    for (auto bad : {"", "-", "-2", "0", "0+", "0-2", "4-2", "2-", "1-2-3", "+2", "2.5", "2++", "２", "2-3+",
                     "4294967296"})
        CHECK(!match_tab(t, std::string("-panes:") + bad));
    for (t.panes = 1; t.panes <= 10; ++t.panes)
        CHECK(match_tab(t, "panes:2+ panes:1-8 -panes:3-5 -panes:7") ==
              (t.panes == 2 || t.panes == 6 || t.panes == 8));
    t.panes = 0;
    CHECK(!match_tab(t, "-panes:2"));
}
