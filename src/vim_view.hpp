#pragma once
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <vte/vte.h>

namespace temper {
GtkWidget *vim_render_switch(VteTerminal *vte);

namespace vim {
struct Style {
    std::string fg, bg;
    int flags;
};
struct Run {
    int x, width, style;
    std::string text;
};
struct Row {
    int y, x, width;
    std::vector<Run> runs;
    int selection_x = 0, selection_width = 0, selection_style = 0;
};
struct Frame {
    int columns = 0, lines = 0;
    int x = 0, y = 0, line = 0, column = 0, cursor_cells = 1;
    std::string mode;
    std::unordered_map<int, Style> styles;
    std::vector<Row> rows;

    // A complete viewport, a cursor-only update, or a compatibility notice.
    // Invalid data always reveals Vim's terminal output.
    bool receive(std::string_view json);
    bool fits(VteTerminal *vte) const;
    void draw(GtkWidget *area, cairo_t *cr, VteTerminal *vte) const;
};
} // namespace vim
} // namespace temper
