#include "config.hpp"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace temper;

int main() {
    auto name = (fs::temp_directory_path() / "temper-config.XXXXXX").string();
    const char *dir = mkdtemp(name.data());
    assert(dir);
    setenv("XDG_STATE_HOME", dir, 1);
    const auto path = name + "/config.toml";
    assert(load_config(path).terminal_mode == "unified");
    std::ofstream(path) << R"(
terminal_mode="vte"
font_scale=2
chrome_font_size="12pt"
chrome_font_scale=1.25
sidebar_width=136
tab_placement="top"
command_history_path="~/logs/h.jsonl"
[keybindings]
open_settings=false
new_tab="Ctrl+Shift+Y"
[external]
unchanged=1234
)";
    auto c = load_config(path);
    assert(c.terminal_mode == "shell" && c.font_scale == 2 && c.sidebar_width == 136);
    assert(c.chrome_pixels() == 20);
    assert(!c.sidebar_visible && c.keybindings.at("open_settings").empty());
    assert(fs::path(c.command_history_path).is_absolute());
    c.terminal_mode = "chat";
    save_config(path, c);
    const auto again = load_config(path);
    assert(again.terminal_mode == "chat" && again.keybindings == c.keybindings);
    std::ostringstream bytes;
    bytes << std::ifstream(path).rdbuf();
    assert(bytes.str().find("1234") != std::string::npos);
    Launch launch;
    std::ostringstream out, err;
    auto *before_out = std::cout.rdbuf(out.rdbuf());
    auto *before_err = std::cerr.rdbuf(err.rdbuf());
    auto cli = [&](std::vector<std::string> args) {
        args.insert(args.begin(), "temper");
        std::vector<char *> argv;
        for (auto &arg : args)
            argv.push_back(arg.data());
        return parse_cli(static_cast<int>(argv.size()), argv.data(), launch);
    };
    assert(cli({"--check-config", "--json", path}) == 0);
    const auto style = name + "/style.toml";
    const auto defaults = load_config(style);
    assert(!defaults.block_compact && defaults.foreground.empty() && defaults.background.empty() &&
           defaults.cursor.empty() && defaults.cursor_foreground.empty());
    std::ofstream(style) << R"toml(
block_compact = true
[colors]
foreground = "#abc"
background = "rgb(12, 34, 56)"
cursor = "tomato"
cursor_foreground = "#002244"
extension = "keep this"
)toml";
    assert(cli({"--check-config", "--json", style}) == 0);
    auto appearance = load_config(style);
    assert(appearance.block_compact && appearance.foreground == "#abc" &&
           appearance.background == "rgb(12, 34, 56)" && appearance.cursor == "tomato" &&
           appearance.cursor_foreground == "#002244");
    appearance.cursor.clear();
    appearance.background = "#887766";
    appearance.block_compact = false;
    save_config(style, appearance);
    const auto edited = load_config(style);
    assert(!edited.block_compact && edited.foreground == "#abc" && edited.background == "#887766" &&
           edited.cursor.empty() && edited.cursor_foreground == "#002244");
    save_config(style, defaults);
    const auto cleared = load_config(style);
    assert(cleared.foreground.empty() && cleared.background.empty() && cleared.cursor.empty() &&
           cleared.cursor_foreground.empty());
    std::ostringstream saved;
    saved << std::ifstream(style).rdbuf();
    assert(saved.str().find("keep this") != std::string::npos);
    assert(saved.str().find("foreground") == std::string::npos);
    std::ofstream(style) << "block_compact=true\n[colors]\ncursor='SECRET'\nforeground='red'\n";
    assert(cli({"--check-config", "--json", style}) != 0);
    const auto partial = load_config(style);
    assert(partial.block_compact && partial.foreground == "red" && partial.cursor.empty());
    appearance.foreground = "SECRET";
    try {
        save_config(style, appearance);
        assert(false);
    } catch (const std::runtime_error &e) {
        assert(std::string(e.what()).find("SECRET") == std::string::npos);
    }
    assert(load_config(style).foreground == "red");
    assert(cli({"--config", path, "--init-config"}) != 0);
    assert(load_config(path).terminal_mode == "chat");
    for (auto raw : {"chrome_font_size = \"17pxt\"", "chrome_font_scale=0", "opacity = nan",
                     "scrollback = true", "scrollback = 1.0", "font = false", "font = \"SECRET",
                     "terminal_mode = \"SECRET\"", "[keybindings]\nx = true", "block_compact=1",
                     "colors=true", "[colors]\nbackground=1", "[colors]\ncursor_foreground='SECRET'"}) {
        std::ofstream(path) << raw;
        assert(cli({"--check-config=" + path, "--json"}) != 0);
    }
    assert(out.str().find("SECRET") == std::string::npos && err.str().find("SECRET") == std::string::npos);
    assert(cli({"-c", path, "--restore-config-backup"}) == 0);
    assert(load_config(path).terminal_mode == "shell");
    assert(fs::exists(path + ".before-restore"));
    assert(cli({"--mode", "Chat", "-d", name, "-e", "echo", "-n", "hello world"}) == -1);
    assert(launch.mode == "chat" && launch.command.size() == 3 && launch.command.back() == "hello world");
    assert(cli({"--safe-mode"}) == -1 && launch.safe && !launch.restore && !launch.session);
    assert(cli({"--safe-mode", "-e", "sh"}) != 0);
    assert(cli({"--terminal", "--", name}) == -1 && launch.mode == "shell" && !launch.session);
    assert(cli({"--ide", path}) == -1 && launch.ide && launch.cwd == name);
    assert(cli({"--doctor", "--json", "-c", path}) == 0);
    assert(cli({"--json"}) != 0 && cli({"-e"}) != 0);
    auto windows = name + "/temper/windows";
    fs::create_directories(windows);
    fs::permissions(windows, fs::perms::owner_all);
    auto file = windows + "/1.ini";
    std::ofstream(file) << R"([Window]
version=1
tabs=2
[Tab 1]
name=hidden-title
[Node 1]
type=columns
[Node 2]
type=chat
cwd=/hidden-dir
[Node 3]
type=shell
[Tab 2]
active=true
[Node 4]
type=unified
)";
    fs::permissions(file, fs::perms::owner_read | fs::perms::owner_write);
    out.str("");
    assert(cli({"--list-windows", "--ids"}) == 0 && out.str() == "1\n");
    out.str("");
    assert(cli({"--inspect-window", "1", "--json"}) == 0);
    assert(out.str().find(R"("panes_per_tab":[2,1])") != std::string::npos);
    assert(out.str().find(R"("selected_tab":2)") != std::string::npos);
    assert(out.str().find(R"("layouts":)") == std::string::npos);
    assert(cli({"--inspect-window=1", "--layouts", "--json"}) == 0);
    assert(out.str().find(R"("layouts":[{"columns":["pane","pane"]},"pane"])") != std::string::npos);
    assert(out.str().find("hidden-") == std::string::npos);
    assert(cli({"--inspect-window", "../1"}) != 0);
    assert(cli({"--inspect-window=1", "--layouts"}) != 0);
    assert(cli({"--list-windows", "--ids", "--json"}) != 0);
    assert(cli({"--restore-window=1", "-e", "echo"}) != 0);
    assert(cli({"--restore-window=1", "--safe-mode"}) != 0);
    assert(cli({"--restore-window=1", "--no-restore"}) != 0);
    assert(cli({"--restore-window=1", "--restore-tab=3"}) != 0);
    assert(cli({"--restore-tab", "1"}) != 0);
    assert(cli({"--restore-tab", "1", "--restore-window", "1"}) == -1 && launch.request);
    auto lease = launch.request;
    out.str("");
    assert(cli({"--list-windows", "--ids"}) == 0 && out.str().empty());
    assert(cli({"--restore-window", "1"}) != -1);
    lease.reset();
    std::ofstream(file) << "[Window]\nversion=1\ntabs=1\n[Node 1]\ntype=rows\n";
    assert(cli({"--inspect-window=1", "--json"}) != 0);
    assert(cli({"--restore-window=1"}) != -1);
    std::cout.rdbuf(before_out);
    std::cerr.rdbuf(before_err);
    fs::remove_all(name);
}
