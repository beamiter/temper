#pragma once

#include <cairo.h>
#include <string>
#include <string_view>
#include <vector>

namespace temper {

std::vector<std::string> wallpaper_names();
std::string wallpaper_title(std::string_view theme);
bool wallpaper_matches(std::string_view theme, std::string_view query);

// Time is the active animation clock. Pass negative coordinates on pointer leave.
// Daylight tracks the local minute independently of the animation clock.
void draw_wallpaper(cairo_t *, std::string_view theme, int width, int height, double seconds,
                    double pointer_x = -1, double pointer_y = -1);

} // namespace temper
