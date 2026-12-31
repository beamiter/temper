#include "themes.hpp"
#include "config.hpp"
#include <cassert>
#include <cmath>

using namespace temper;

static bool same_rgb(const GdkRGBA &color, const char *value) {
    GdkRGBA expected;
    assert(gdk_rgba_parse(&expected, value));
    return std::abs(color.red - expected.red) < 1e-5 && std::abs(color.green - expected.green) < 1e-5 &&
           std::abs(color.blue - expected.blue) < 1e-5;
}

int main() {
    Config c;
    const auto original = terminal_colors(c);
    assert(same_rgb(original.foreground, "#d9e5ef") && same_rgb(original.background, "#111820"));
    assert(same_rgb(original.cursor, "#9ac6ff") && same_rgb(original.cursor_foreground, "#111820"));
    assert(original.background.alpha == .83f && original.cursor_foreground.alpha == 1.f);

    c.background = "#102030";
    c.opacity = .5;
    const auto background = terminal_colors(c);
    assert(same_rgb(background.background, "#102030") && background.background.alpha == .415f);
    assert(gdk_rgba_equal(&original.cursor_foreground, &background.cursor_foreground));

    c.foreground = "tomato";
    c.cursor = "rgb(18, 52, 86)";
    c.cursor_foreground = "#abc";
    c.workspace_wallpaper = false;
    const auto custom = terminal_colors(c);
    assert(same_rgb(custom.foreground, "#ff6347") && same_rgb(custom.cursor, "#123456"));
    assert(same_rgb(custom.cursor_foreground, "#aabbcc") && custom.background.alpha == .5f);
    for (size_t i = 0; i < original.ansi.size(); ++i)
        assert(gdk_rgba_equal(&original.ansi[i], &custom.ansi[i]));

    c.theme = "light";
    c.background.clear();
    c.cursor = "invalid";
    const auto light = terminal_colors(c);
    assert(same_rgb(light.background, "#fafafa") && same_rgb(light.cursor, "#323232"));
    assert(gdk_rgba_equal(&light.foreground, &custom.foreground));
    assert(gdk_rgba_equal(&light.cursor_foreground, &custom.cursor_foreground));
}
