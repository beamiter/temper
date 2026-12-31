#pragma once

#include <array>
#include <gdk/gdk.h>
#include <string>
#include <vector>

namespace temper {
struct Config;
struct TerminalColors {
    GdkRGBA foreground, background, cursor, cursor_foreground;
    std::array<GdkRGBA, 16> ansi;
};
TerminalColors terminal_colors(const Config &config);
std::vector<std::string> themes();
} // namespace temper
