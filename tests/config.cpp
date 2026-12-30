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
    const char* dir = mkdtemp(name.data());
    assert(dir);
    const auto path = name + "/config.toml";
    assert(load_config(path).terminal_mode == "unified");
    std::ofstream(path) << R"(
terminal_mode="vte"
font_scale=2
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
    auto* before_out = std::cout.rdbuf(out.rdbuf());
    auto* before_err = std::cerr.rdbuf(err.rdbuf());
    auto cli = [&](std::vector<std::string> args) {
        args.insert(args.begin(), "temper");
        std::vector<char*> argv;
        for (auto& arg : args) argv.push_back(arg.data());
        return parse_cli(static_cast<int>(argv.size()), argv.data(), launch);
    };
    assert(cli({"--check-config", "--json", path}) == 0);
    assert(cli({"--config", path, "--init-config"}) != 0);
    assert(load_config(path).terminal_mode == "chat");
    for (auto raw : {"opacity = nan", "scrollback = true", "scrollback = 1.0", "font = false",
                     "font = \"SECRET", "terminal_mode = \"SECRET\"", "[keybindings]\nx = true"}) {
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
    std::cout.rdbuf(before_out);
    std::cerr.rdbuf(before_err);
    fs::remove_all(name);
}
