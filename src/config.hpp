#pragma once
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace temper {
struct Config {
    std::string terminal_mode = "unified", shell = "/bin/bash", theme = "default";
    std::string foreground, background, cursor, cursor_foreground;
    void validate_colors() const;
    std::string font = "Monospace 12", welcome_theme = "winter", tab_placement = "sidebar";
    std::string sidebar_view = "tabs", command_history_path;
    std::string ai_provider = "openai", ai_base_url, ai_model;
    int scrollback = 5000, max_visible_blocks = 200, sidebar_width = 237;
    int notify_long_block_threshold_ms = 10000, ai_max_tokens = 1024;
    double font_scale = 1, chrome_font_scale = 1, opacity = 1;
    std::string chrome_font_size = "14px";
    double chrome_pixels() const;
    bool command_history_enabled = true, notify_long_blocks = true;
    bool terminal_media = true;
    bool block_compact = false;
    bool workspace_wallpaper = true, wallpaper_animation = true;
    bool show_welcome_on_startup = true, sidebar_visible = true, bottom_bar = true;
    bool ai_enabled = true, ai_share_command_context = false, eva_companion_enabled = true;
    std::map<std::string, std::string> keybindings;
};
struct RestoreRequest;
struct Launch {
    std::string config, mode, cwd;
    bool safe = false, restore = true, session = true, ide = false;
    std::vector<std::string> command;
    std::shared_ptr<RestoreRequest> request;
};
int list_windows(bool ids, bool json);
int inspect_window(unsigned id, bool json, bool layouts);
std::shared_ptr<RestoreRequest> request_window(unsigned id, unsigned tab, const char *reviewed = nullptr);
std::string state_dir();
Config load_config(const std::string &path);
void save_config(const std::string &path, const Config &config);
// A return value of -1 starts the GUI.
int parse_cli(int argc, char **argv, Launch &launch, const char *reviewed = nullptr);
} // namespace temper
