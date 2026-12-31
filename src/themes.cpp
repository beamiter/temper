#include "themes.hpp"
#include "terminal.hpp"

#include <algorithm>
#include <array>
#include <string_view>

namespace temper {
namespace {
struct Palette {
    std::string_view name;
    unsigned foreground, background, cursor;
    std::array<unsigned, 16> ansi;
};

// jterm_core 5271d1a4 TerminalColors and WIRE_COLOR_DEFAULTS, with the
// additional gruvbox-light preset from Forge and Anvil's GTK configuration.
constexpr Palette presets[] = {
    {"dark",
     0xd9e5ef,
     0x111820,
     0x9ac6ff,
     {0x000000, 0xcd3131, 0x0dbc79, 0xe5e510, 0x2472c8, 0xbc3fbc, 0x11a8cd, 0xe5e5e5, 0x666666, 0xf14c4c,
      0x23d18b, 0xf5f543, 0x3b8eea, 0xd670d6, 0x29b8db, 0xffffff}},
    {"light",
     0x141414,
     0xfafafa,
     0x323232,
     {0x000000, 0xc80000, 0x00b400, 0xb48c00, 0x0050c8, 0xc800c8, 0x00aaaa, 0xc8c8c8, 0x646464, 0xff0000,
      0x00ff00, 0xffc800, 0x0064ff, 0xff00ff, 0x00c8c8, 0xffffff}},
    {"solarized-dark",
     0x839496,
     0x002b36,
     0x859900,
     {0x073642, 0xdc322f, 0x859900, 0xb58900, 0x268bd2, 0x6c71c4, 0x2aa198, 0x839496, 0x657b83, 0xcb4b4b,
      0x586e75, 0x657b83, 0x839496, 0x6c71c4, 0x93a1a1, 0xfdf6e3}},
    {"solarized-light",
     0x657b83,
     0xfdf6e3,
     0x657b83,
     {0x073642, 0xdc322f, 0x859900, 0xb58900, 0x268bd2, 0x6c71c4, 0x2aa198, 0xeee8d5, 0x002b36, 0xcb4b16,
      0x586e75, 0x657b83, 0x839496, 0x6c71c4, 0x93a1a1, 0xfdf6e3}},
    {"monokai",
     0xf8f8f2,
     0x272822,
     0xf8f8f0,
     {0x272822, 0xf92672, 0xa6e22e, 0xf4bf75, 0x66d9ef, 0xae81ff, 0xa1efe4, 0xf8f8f2, 0x75715e, 0xf92672,
      0xa6e22e, 0xfd971f, 0x66d9ef, 0xae81ff, 0xa1efe4, 0xf9f8f5}},
    {"dracula",
     0xf8f8f2,
     0x282a36,
     0xf8f8f2,
     {0x21222c, 0xff5555, 0x50fa7b, 0xf1fa8c, 0xbd93f9, 0xff79c6, 0x8be9fd, 0xf8f8f2, 0x6272a4, 0xff6e6e,
      0x69ff94, 0xffffa5, 0xd2acff, 0xff92d5, 0xa4ffff, 0xffffff}},
    {"nord",
     0xd8dee9,
     0x2e3440,
     0xd8dee9,
     {0x3b4252, 0xbf616a, 0xa3be8c, 0xebcb8b, 0x81a1c1, 0xb48ead, 0x88c0d0, 0xe5e9f0, 0x4c566a, 0xbf616a,
      0xa3be8c, 0xebcb8b, 0x81a1c1, 0xb48ead, 0x8fbcbb, 0xeceff4}},
    {"gruvbox-dark",
     0xebdbb2,
     0x282828,
     0xebdbb2,
     {0x282828, 0xcc241d, 0x98971a, 0xd79921, 0x458588, 0xb16286, 0x689d6a, 0xa89984, 0x928374, 0xfb4934,
      0xb8bb26, 0xfabd2f, 0x83a598, 0xd3869b, 0x8ec07c, 0xebdbb2}},
    {"tokyo-night",
     0xc0caf5,
     0x1a1b26,
     0xc0caf5,
     {0x15161e, 0xf7768e, 0x9ece6a, 0xe0af68, 0x7aa2f7, 0xbb9af7, 0x7dcfff, 0xc0caf5, 0x414868, 0xf7768e,
      0x9ece6a, 0xe0af68, 0x7aa2f7, 0xbb9af7, 0x7dcfff, 0xc8d3f5}},
    {"one-dark",
     0xabb2bf,
     0x282c34,
     0xabb2bf,
     {0x282c34, 0xe06c75, 0x98c379, 0xe5c07b, 0x61afef, 0xc678dd, 0x56b6c2, 0xabb2bf, 0x5c6370, 0xe06c75,
      0x98c379, 0xe5c07b, 0x61afef, 0xc678dd, 0x56b6c2, 0xc8ccd4}},
    {"catppuccin-mocha",
     0xcdd6f4,
     0x1e1e2e,
     0xf5e0dc,
     {0x45475a, 0xf38ba8, 0xa6e3a1, 0xf9e2af, 0x89b4fa, 0xcba6f7, 0x94e2d5, 0xbac2de, 0x585b70, 0xf38ba8,
      0xa6e3a1, 0xf9e2af, 0x89b4fa, 0xcba6f7, 0x94e2d5, 0xcdd6f4}},
    {"gruvbox-light",
     0x3c3836,
     0xfbf1c7,
     0x3c3836,
     {0xfbf1c7, 0xcc241d, 0x98971a, 0xd79921, 0x458588, 0xb16286, 0x689d6a, 0x7c6f64, 0x928374, 0x9d0006,
      0x79740e, 0xb57614, 0x076678, 0x8f3f71, 0x427b58, 0x3c3836}},
};

GdkRGBA rgb(unsigned value) {
    return {((value >> 16) & 255) / 255.f, ((value >> 8) & 255) / 255.f, (value & 255) / 255.f, 1.f};
}

constexpr auto preferred_font = "JetBrainsMono Nerd Font Mono";
struct FontCatalog {
    bool has_preferred = false;
    std::string icons;

    explicit FontCatalog(PangoContext *context) {
        PangoFontFamily **families = nullptr;
        int count = 0, best = 6;
        pango_context_list_families(context, &families, &count);
        for (int i = 0; i < count; ++i) {
            std::string_view name = pango_font_family_get_name(families[i]);
            if (g_ascii_strcasecmp(name.data(), preferred_font) == 0)
                has_preferred = true;
            int rank;
            if (name.ends_with("Nerd Font Mono"))
                rank = 0;
            else if (name.ends_with("Nerd Font"))
                rank = 2;
            else if (name.ends_with("Nerd Font Propo"))
                rank = 4;
            else
                continue;
            if (!name.starts_with("Symbols"))
                ++rank;
            if (rank < best || (rank == best && name < icons)) {
                best = rank;
                icons = name;
            }
        }
        g_free(families);
    }
};

void apply_font(VteTerminal *vte, const Config &config) {
    static const FontCatalog catalog(gtk_widget_get_pango_context(GTK_WIDGET(vte)));
    auto *desc = pango_font_description_from_string(config.font.c_str());
    auto *raw = pango_font_description_get_family(desc);
    std::string family = raw ? raw : "";
    if (family.empty() || (!catalog.has_preferred && !g_ascii_strcasecmp(family.c_str(), preferred_font)))
        family = "Monospace";
    if (!catalog.icons.empty() && family.find("Nerd Font") == std::string::npos)
        family += "," + catalog.icons;
    pango_font_description_set_family(desc, family.c_str());
    if (pango_font_description_get_size(desc) <= 0)
        pango_font_description_set_size(desc, 12 * PANGO_SCALE);
    vte_terminal_set_font(vte, desc);
    pango_font_description_free(desc);
    vte_terminal_set_font_scale(vte, config.font_scale);
}
} // namespace

std::vector<std::string> themes() {
    std::vector<std::string> names{"default"};
    for (const auto &preset : presets)
        names.emplace_back(preset.name);
    return names;
}

TerminalColors terminal_colors(const Config &config) {
    auto found = std::ranges::find(presets, config.theme, &Palette::name);
    const auto &palette = found == std::end(presets) ? presets[0] : *found;
    auto color = [](const std::string &value, unsigned fallback) {
        GdkRGBA parsed;
        return !value.empty() && gdk_rgba_parse(&parsed, value.c_str()) ? parsed : rgb(fallback);
    };
    TerminalColors result;
    result.foreground = color(config.foreground, palette.foreground);
    result.background = color(config.background, palette.background);
    result.cursor = color(config.cursor, palette.cursor);
    result.cursor_foreground = color(config.cursor_foreground, palette.background);
    result.background.alpha = static_cast<float>(config.opacity * (config.workspace_wallpaper ? 0.83 : 1.0));
    std::ranges::transform(palette.ansi, result.ansi.begin(), rgb);
    return result;
}

void Terminal::apply(const Config &config) {
    const auto colors = terminal_colors(config);
    vte_terminal_set_colors(vte, &colors.foreground, &colors.background, colors.ansi.data(),
                            colors.ansi.size());
    vte_terminal_set_color_background(vte, &colors.background);
    vte_terminal_set_color_cursor(vte, &colors.cursor);
    vte_terminal_set_color_cursor_foreground(vte, &colors.cursor_foreground);
    vte_terminal_set_scrollback_lines(vte, config.scrollback);
    apply_font(vte, config);
}
} // namespace temper
