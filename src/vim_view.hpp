#pragma once
#include "vim_picker.hpp"
#include "vim_position.hpp"
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <vte/vte.h>

namespace temper {
namespace project_search {
struct Match;
}
enum class IdeAction;
GtkWidget *vim_render_switch(VteTerminal *vte);

namespace vim {
enum class LanguageAction { Inspect, Definition, Hover, References, Format, Rename };
struct LanguageReply {
    std::string status, capabilities = "00000", symbol = "-";
    unsigned ticket = 0;
    std::string payload{};
};
bool identifier(std::string_view name);
void language_request(VteTerminal *vte, LanguageAction action, unsigned ticket, std::string_view name,
                      std::function<void(LanguageReply)> reply);

Position navigation_state(VteTerminal *vte);
bool same_context(VteTerminal *vte, unsigned ticket);
void navigate(VteTerminal *vte, IdeAction action, Position target, std::function<void(LanguageReply)> reply);
void open_file(VteTerminal *vte, Position target, const std::string &absolute_path,
               std::function<void(LanguageReply)> reply);

void publish_search(VteTerminal *vte, unsigned ticket, const std::vector<project_search::Match> &matches,
                    std::function<void(LanguageReply)> reply, bool build = false);
void list_choices(VteTerminal *vte, unsigned ticket, Source kind, std::function<void(Choices)> reply);
void preview_choice(VteTerminal *vte, unsigned ticket, const Target &target, std::function<void(Peek)> reply);
void select_choice(VteTerminal *vte, unsigned ticket, const Target &item,
                   std::function<void(LanguageReply)> reply);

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
struct Overlay {
    int y;
    Run run;
};
struct Frame {
    int columns = 0, lines = 0;
    int x = 0, y = 0, line = 0, column = 0, cursor_cells = 1;
    std::string mode;
    std::unordered_map<int, Style> styles;
    std::vector<Row> rows;
    std::vector<Overlay> overlays;

    // A complete viewport, a cursor-only update, or a compatibility notice.
    // Invalid data always reveals Vim's terminal output.
    bool receive(std::string_view json);
    bool fits(VteTerminal *vte) const;
    void draw(GtkWidget *area, cairo_t *cr, VteTerminal *vte) const;
};
} // namespace vim
} // namespace temper
