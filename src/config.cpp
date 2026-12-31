#include "config.hpp"

#include <gdk/gdk.h>
#include <gio/gio.h>
#include <toml++/toml.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <type_traits>

namespace temper {
namespace fs = std::filesystem;

std::string state_dir() {
    return (fs::path(g_get_user_state_dir()) / "temper").string();
}

double Config::chrome_pixels() const {
    std::string_view size = chrome_font_size;
    bool pixels = size.ends_with("px");
    if (pixels || size.ends_with("pt"))
        size.remove_suffix(2);
    double n = 0;
    auto [end, ec] = std::from_chars(size.data(), size.data() + size.size(), n, std::chars_format::fixed);
    if (ec != std::errc{} || end != size.data() + size.size() || !(n >= 4 && n <= 96))
        throw std::runtime_error("chrome_font_size must be a size between 4 and 96 in px or pt");
    return n * (pixels ? 1. : 96. / 72.) * chrome_font_scale;
}

namespace {
using Error = std::runtime_error;

std::string expand_home(const std::string &path) {
    if (path.starts_with("~/"))
        return std::string(g_get_home_dir()) + path.substr(1);
    return path;
}

std::string mode_name(std::string name) {
    for (auto &c : name)
        c = g_ascii_tolower(c);
    if (name == "vte")
        return "shell";
    if (name == "block" || name == "chat" || name == "shell" || name == "unified")
        return name;
    throw Error("terminal_mode must be shell, block, unified or chat");
}

template <class C, class Visitor> void fields(C &c, Visitor visit) {
    visit("terminal_mode", c.terminal_mode);
    visit("shell", c.shell);
    visit("theme", c.theme);
    visit("font", c.font);
    visit("welcome_theme", c.welcome_theme);
    visit("tab_placement", c.tab_placement);
    visit("sidebar_view", c.sidebar_view);
    visit("command_history_path", c.command_history_path);
    visit("ai_provider", c.ai_provider);
    visit("ai_base_url", c.ai_base_url);
    visit("ai_model", c.ai_model);
    visit("scrollback", c.scrollback);
    visit("max_visible_blocks", c.max_visible_blocks);
    visit("sidebar_width", c.sidebar_width);
    visit("notify_long_block_threshold_ms", c.notify_long_block_threshold_ms);
    visit("ai_max_tokens", c.ai_max_tokens);
    visit("font_scale", c.font_scale);
    visit("chrome_font_scale", c.chrome_font_scale);
    visit("chrome_font_size", c.chrome_font_size);
    visit("opacity", c.opacity);
    visit("command_history_enabled", c.command_history_enabled);
    visit("notify_long_blocks", c.notify_long_blocks);
    visit("terminal_media", c.terminal_media);
    visit("block_compact", c.block_compact);
    visit("workspace_wallpaper", c.workspace_wallpaper);
    visit("wallpaper_animation", c.wallpaper_animation);
    visit("show_welcome_on_startup", c.show_welcome_on_startup);
    visit("sidebar_visible", c.sidebar_visible);
    visit("bottom_bar", c.bottom_bar);
    visit("ai_enabled", c.ai_enabled);
    visit("ai_share_command_context", c.ai_share_command_context);
    visit("eva_companion_enabled", c.eva_companion_enabled);
}

bool plain(const std::string &value) {
    return std::none_of(value.begin(), value.end(), [](unsigned char c) { return c < 32 || c == 127; });
}

constexpr std::pair<const char *, std::string Config::*> color_fields[] = {
    {"foreground", &Config::foreground},
    {"background", &Config::background},
    {"cursor", &Config::cursor},
    {"cursor_foreground", &Config::cursor_foreground}};

bool valid_color(const std::string &value) {
    GdkRGBA rgba;
    return value.empty() || (value.size() <= 256 && plain(value) && gdk_rgba_parse(&rgba, value.c_str()));
}

void validate(const Config &c) {
    auto range = [](double value, double low, double high, const char *key) {
        if (!(low <= value && value <= high))
            throw Error(std::string(key) + " out of range");
    };
    range(c.opacity, .01, 1, "opacity");
    range(c.font_scale, .1, 10, "font_scale");
    range(c.chrome_font_scale, .1, 10, "chrome_font_scale");
    c.chrome_pixels();
    c.validate_colors();
    range(c.scrollback, 0, 1000000, "scrollback");
    range(c.max_visible_blocks, 1, 100000, "max_visible_blocks");
    range(c.sidebar_width, 120, 800, "sidebar_width");
    range(c.notify_long_block_threshold_ms, 0, 86400000, "notify_long_block_threshold_ms");
    range(c.ai_max_tokens, 64, 32768, "ai_max_tokens");
    mode_name(c.terminal_mode);
    if (c.shell.empty() || c.font.empty())
        throw Error("shell and font must be nonempty");
    if (c.tab_placement != "top" && c.tab_placement != "sidebar")
        throw Error("invalid tab_placement");
    if (c.sidebar_view != "tabs" && c.sidebar_view != "files")
        throw Error("invalid sidebar_view");
    if (!c.command_history_path.empty() && !fs::path(expand_home(c.command_history_path)).is_absolute())
        throw Error("command_history_path requires an absolute or ~/ path");
    static constexpr std::string_view themes[] = {"winter",   "christmas", "rain",      "aurora",
                                                  "sakura",   "aura",      "ocean",     "meteors",
                                                  "daylight", "dunes",     "fireflies", "orbit"};
    if (std::find(std::begin(themes), std::end(themes), c.welcome_theme) == std::end(themes))
        throw Error("invalid welcome_theme");
}

std::string read_file(const std::string &path) {
    std::error_code ec;
    if (!fs::is_regular_file(path, ec) || fs::file_size(path, ec) > 4 * 1024 * 1024)
        throw Error("expected a readable configuration file up to 4 MiB");
    std::ifstream f(path);
    if (!f)
        throw Error("cannot read configuration");
    std::ostringstream buf;
    buf << f.rdbuf();
    return buf.str();
}

toml::table parse(const std::string &raw) {
    try {
        return toml::parse(raw);
    } catch (const toml::parse_error &e) {
        throw Error("invalid TOML on line " + std::to_string(e.source().begin.line));
    }
}

Config decode(const toml::table &t, bool runtime = false) {
    Config c;
    fields(c, [&](const char *name, auto &target) {
        using T = std::decay_t<decltype(target)>;
        auto *n = t.get(name);
        if (!n)
            return;
        auto val = [&] {
            if constexpr (std::is_same_v<T, int>) {
                if (!n->is_integer())
                    throw Error(std::string("expected integer for ") + name);
                return n->value<int>();
            } else
                return n->value_exact<T>();
        }();
        if constexpr (std::is_same_v<T, double>) {
            if (n->is_integer())
                val = n->value<double>();
        }
        if (!val)
            throw Error(std::string("invalid type for ") + name);
        if constexpr (std::is_same_v<T, std::string>) {
            if (!plain(*val))
                throw Error(std::string("control characters in ") + name);
        }
        target = *val;
    });
    if (const auto *colors = t.get("colors")) {
        if (!colors->is_table())
            throw Error("colors must be a table");
        for (auto [name, member] : color_fields) {
            if (const auto *node = colors->as_table()->get(name)) {
                auto value = node->value_exact<std::string>();
                if (!value)
                    throw Error(std::string("expected a string for colors.") + name);
                // A malformed color shouldn't disable the whole theme at startup.
                // --check-config, backup restore and explicit edits remain strict.
                if (!runtime || valid_color(*value))
                    c.*member = std::move(*value);
            }
        }
    }
    if (const auto *keys = t.get("keybindings")) {
        if (!keys->is_table())
            throw Error("keybindings must be a table");
        for (const auto &[key, node] : *keys->as_table()) {
            const auto value = node.value_exact<std::string>();
            if (value && !value->empty() && plain(*value))
                c.keybindings[std::string(key.str())] = *value;
            else if (node.value_exact<bool>() == false)
                c.keybindings[std::string(key.str())] = "";
            else
                throw Error("expected a shortcut or false in keybindings");
        }
    }
    if (!t.contains("sidebar_visible"))
        c.sidebar_visible = c.tab_placement == "sidebar";
    c.terminal_mode = mode_name(c.terminal_mode);
    c.command_history_path =
        c.command_history_path.empty() ? state_dir() + "/history.jsonl" : expand_home(c.command_history_path);
    validate(c);
    return c;
}

std::string encode(toml::table t, const Config &c) {
    validate(c);
    fields(c, [&](const char *name, const auto &value) {
        if (std::string_view(name) == "command_history_path" &&
            (c.command_history_path.empty() || c.command_history_path == state_dir() + "/history.jsonl"))
            t.erase(name);
        else
            t.insert_or_assign(name, value);
    });
    if (t.contains("colors") && !t["colors"].is_table())
        throw Error("colors must be a table");
    auto &colors = *t.emplace("colors", toml::table{}).first->second.as_table();
    for (auto [name, member] : color_fields) {
        if ((c.*member).empty())
            colors.erase(name);
        else
            colors.insert_or_assign(name, c.*member);
    }
    if (colors.empty())
        t.erase("colors");
    if (!c.keybindings.empty()) {
        toml::table keys;
        for (const auto &[name, value] : c.keybindings) {
            if (value.empty())
                keys.insert(name, false);
            else
                keys.insert(name, value);
        }
        t.insert_or_assign("keybindings", std::move(keys));
    } else
        t.erase("keybindings");
    decode(t);
    std::ostringstream out;
    out << "# Temper configuration. Use temper --check-config to validate changes.\n" << t << '\n';
    return out.str();
}

void ensure_parent(const std::string &path) {
    auto folder = fs::path(path).parent_path();
    if (!folder.empty() && g_mkdir_with_parents(folder.c_str(), 0700))
        throw Error("cannot create configuration directory");
}

void replace_file(const std::string &file, const std::string &data) {
    auto flags = GFileSetContentsFlags(G_FILE_SET_CONTENTS_CONSISTENT | G_FILE_SET_CONTENTS_DURABLE);
    if (!g_file_set_contents_full(file.c_str(), data.data(), data.size(), flags, 0600, nullptr))
        throw Error("cannot update configuration or backup");
}

void init_config(const std::string &file) {
    ensure_parent(file);
    const auto data = encode({}, Config{});
    GFile *target = g_file_new_for_path(file.c_str());
    GFileOutputStream *stream = g_file_create(target, G_FILE_CREATE_PRIVATE, nullptr, nullptr);
    g_object_unref(target);
    if (!stream)
        throw Error("cannot create configuration, existing files will not be overwritten");
    bool ok = g_output_stream_write_all(G_OUTPUT_STREAM(stream), data.data(), data.size(), nullptr, nullptr,
                                        nullptr);
    ok = g_output_stream_close(G_OUTPUT_STREAM(stream), nullptr, nullptr) && ok;
    g_object_unref(stream);
    if (!ok)
        throw Error("failed to write configuration");
}

std::string backup(const std::string &file, int index) {
    return file + ".bak" + (index == 0 ? std::string() : "." + std::to_string(index));
}

void restore(const std::string &file) {
    for (int i = 0; i < 3; ++i) {
        std::string data;
        try {
            data = read_file(backup(file, i));
            decode(parse(data));
        } catch (const Error &) {
            continue;
        }
        if (fs::exists(file))
            replace_file(file + ".before-restore", read_file(file));
        replace_file(file, data);
        return;
    }
    throw Error("no valid configuration backup");
}

constexpr char help[] = R"(Temper · C++ terminal workspace
Usage
  temper [OPTIONS] [DIRECTORY]
  temper --terminal [--] [DIRECTORY]
  temper --ide [--] [DIRECTORY|FILE]
  temper [OPTIONS] --execute COMMAND [ARG...]

Options
  -c, --config PATH           Override TEMPER_CONFIG or the XDG default
  -d, --working-directory DIR Start in DIR
  -e, --execute, --           Use all remaining arguments for the child
      --mode MODE             shell (vte), block, unified or chat
      --no-restore            Skip workspace restore
      --manage [--title TITLE] [--] COMMAND [ARG...]
                              Run an explicitly managed local tmux session
      --jterm-live-sessions --table [--filter TEXT]
      --jterm-reattach --pick [--filter TEXT]
      --restore-window ID     Restore only this saved window
      --restore-tab N         Focus tab N (1-based) in the requested window
      --list-windows [--json | --ids]
                              List available saved windows, newest first
      --inspect-window ID [--json [--layouts]]
                              Show pane counts and optional anonymous layouts
      --safe-mode             Start an isolated shell
      --doctor [--json]       Check configuration, shell and display
      --check-config [PATH] [--json]
                              Check TOML and supported settings
      --config-path           Print the effective config path
      --init-config           Create a new config without replacing a file
      --print-default-config  Print the default settings
      --restore-config-backup Restore the newest valid backup
      --generate-completion SH   Print completions for bash, zsh, fish or pwsh
      --shell-integration SH
                              Print bash, fish, zsh or pwsh integration
  -h, --help                  Show this help
  -V, --version               Show the version
)";

int report(const std::string &path, bool doctor, bool json, bool required) {
    Config c;
    std::string issue;
    try {
        if (required && !fs::exists(path))
            throw Error("configuration file missing");
        if (!path.empty() && fs::exists(path))
            c = decode(parse(read_file(path)));
    } catch (const fs::filesystem_error &) {
        issue = "configuration file unavailable";
    } catch (const Error &e) {
        issue = e.what();
    }
    auto *executable = g_find_program_in_path(c.shell.c_str());
    bool shell = executable != nullptr;
    g_free(executable);
    bool display = g_getenv("DISPLAY") || g_getenv("WAYLAND_DISPLAY");
    if (json) {
        // All issue strings originate in validation and contain no user values.
        std::cout << "{\"ok\":" << (issue.empty() ? "true" : "false") << ",\"error\":\"" << issue << "\"";
        if (doctor)
            std::cout << ",\"shell_available\":" << (shell ? "true" : "false")
                      << ",\"display_configured\":" << (display ? "true" : "false");
        std::cout << "}\n";
    } else {
        std::cout << "Configuration: " << (issue.empty() ? "OK" : issue) << '\n';
        if (doctor)
            std::cout << "Shell: " << (shell ? "available" : "missing")
                      << "\nDisplay: " << (display ? "configured" : "unset") << '\n';
    }
    return issue.empty() ? 0 : 1;
}
} // namespace

void Config::validate_colors() const {
    for (auto [name, member] : color_fields)
        if (!valid_color(this->*member))
            throw Error(std::string("Invalid color for ") + name);
}

Config load_config(const std::string &path) {
    if (path.empty() || !fs::exists(path))
        return decode({});
    return decode(parse(read_file(path)), true);
}

void save_config(const std::string &path, const Config &config) {
    ensure_parent(path);
    const auto previous = fs::exists(path) ? read_file(path) : std::string();
    const auto data = encode(parse(previous), config);
    if (data == previous)
        return;
    if (!previous.empty()) {
        for (int i = 2; i > 0; --i) {
            const auto older = backup(path, i - 1);
            if (fs::exists(older))
                replace_file(backup(path, i), read_file(older));
        }
        replace_file(backup(path, 0), previous);
    }
    replace_file(path, data);
}

int parse_cli(int argc, char **argv, Launch &launch, const char *reviewed) try {
    launch = {};
    const char *override_path = g_getenv("TEMPER_CONFIG");
    launch.config = override_path && *override_path
                        ? expand_home(override_path)
                        : (fs::path(g_get_user_config_dir()) / "temper/config.toml").string();
    bool json = false, explicit_config = false;
    std::string utility, check_path;
    bool ids = false, layouts = false;
    unsigned inspect_id = 0, restore_id = 0, restore_tab = 0;
    auto number = [](const std::string &s, unsigned &dest) {
        if (dest)
            throw Error("duplicate window ID or tab index");
        auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), dest);
        if (ec != std::errc{} || end != s.data() + s.size() || !dest || s.front() == '0')
            throw Error("expected a positive decimal window ID or tab number");
    };
    auto set_utility = [&](const std::string &name) {
        if (!utility.empty())
            throw Error("select one utility only");
        utility = name;
    };
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto pos = arg.starts_with("--") ? arg.find('=') : std::string::npos;
        auto flag = arg.substr(0, pos);
        auto value = [&]() -> std::string {
            if (pos != std::string::npos && pos + 1 < arg.size())
                return arg.substr(pos + 1);
            if (pos == std::string::npos && ++i < argc && *argv[i] && *argv[i] != '-')
                return argv[i];
            throw Error("missing option argument");
        };
        if (flag == "-c" || flag == "--config") {
            launch.config = expand_home(value());
            explicit_config = true;
        } else if (flag == "--mode")
            launch.mode = mode_name(value());
        else if (flag == "-d" || flag == "--working-directory")
            launch.cwd = value();
        else if (flag == "--check-config") {
            set_utility(flag);
            if (pos != std::string::npos || (i + 1 < argc && *argv[i + 1] != '-'))
                check_path = value();
        } else if (arg == "--ide")
            launch.ide = true;
        else if (arg == "--terminal") {
            if (i != 1)
                throw Error("use --terminal [--] [DIRECTORY] alone");
            launch.restore = launch.session = false;
            launch.mode = "shell";
            if (argc == 2)
                break;
            if (argc == 3 && *argv[2] != '-')
                launch.cwd = argv[2];
            else if (argc == 4 && std::string_view(argv[2]) == "--")
                launch.cwd = argv[3];
            else
                throw Error("use --terminal [--] [DIRECTORY] alone");
            break;
        } else if (arg == "--" && launch.ide && i == 2 && argc == 4)
            launch.cwd = argv[++i];
        else if (arg == "--safe-mode")
            launch.safe = true;
        else if (arg == "--no-restore")
            launch.restore = false;
        else if (flag == "--restore-window")
            number(value(), restore_id);
        else if (flag == "--restore-tab")
            number(value(), restore_tab);
        else if (arg == "--list-windows")
            set_utility(arg);
        else if (flag == "--inspect-window") {
            set_utility(flag);
            number(value(), inspect_id);
        } else if (arg == "--layouts")
            layouts = true;
        else if (arg == "--ids")
            ids = true;
        else if (arg == "-e" || arg == "--execute" || arg == "--") {
            if (i + 1 >= argc || !*argv[i + 1])
                throw Error("missing child command");
            launch.command.assign(argv + i + 1, argv + argc);
            launch.restore = launch.session = false;
            break;
        } else if (arg == "--json")
            json = true;
        else if (arg == "--help" || arg == "-h" || arg == "--version" || arg == "-V" || arg == "--doctor" ||
                 arg == "--init-config" || arg == "--restore-config-backup" || arg == "--config-path" ||
                 arg == "--print-config-path" || arg == "--print-default-config")
            set_utility(arg);
        else if (arg.empty() || arg.starts_with('-'))
            throw Error("unknown option, see --help");
        else if (!launch.cwd.empty())
            throw Error("only one directory may be specified");
        else
            launch.cwd = arg;
    }
    if (json && utility != "--doctor" && utility != "--check-config" && utility != "--list-windows" &&
        !inspect_id)
        throw Error("--json requires a reporting utility");
    if (ids && (utility != "--list-windows" || json))
        throw Error("--ids requires --list-windows without --json");
    if (layouts && !(json && inspect_id))
        throw Error("--layouts requires --inspect-window ID --json");
    if (restore_tab && !restore_id)
        throw Error("--restore-tab requires --restore-window ID");
    if (restore_id && (!utility.empty() || launch.safe || launch.ide || !launch.restore ||
                       !launch.cwd.empty() || !launch.command.empty()))
        throw Error("incompatible options with --restore-window");
    if (!utility.empty()) {
        if (utility == "--check-config" && check_path.empty())
            check_path.swap(launch.cwd);
        if (launch.safe || launch.ide || !launch.restore || !launch.mode.empty() || !launch.cwd.empty())
            throw Error("launch options cannot accompany a utility");
        if (utility == "--list-windows")
            return list_windows(ids, json);
        if (inspect_id)
            return inspect_window(inspect_id, json, layouts);
        if (utility == "--help" || utility == "-h")
            std::cout << help;
        else if (utility == "--version" || utility == "-V")
            std::cout << "temper 0.33.0\n";
        else if (utility == "--config-path" || utility == "--print-config-path")
            std::cout << launch.config << '\n';
        else if (utility == "--print-default-config")
            std::cout << encode({}, Config{});
        else if (utility == "--init-config")
            init_config(launch.config);
        else if (utility == "--restore-config-backup")
            restore(launch.config);
        else
            return report(check_path.empty() ? launch.config : expand_home(check_path), utility == "--doctor",
                          json, explicit_config || !check_path.empty());
        return 0;
    }
    if ((launch.safe || launch.ide) &&
        (!launch.command.empty() || !launch.mode.empty() || (launch.safe && launch.ide)))
        throw Error("incompatible launch options");
    if (launch.safe || launch.ide) {
        launch.mode = "shell";
        launch.restore = launch.session = false;
    }
    if (!launch.cwd.empty())
        launch.restore = false;
    const auto cwd = launch.cwd.empty() ? fs::current_path() : fs::absolute(expand_home(launch.cwd));
    launch.cwd = cwd.string();
    if (launch.ide) {
        launch.command = {"vim"};
        if (!fs::is_directory(cwd)) {
            launch.command.insert(launch.command.end(), {"--", launch.cwd});
            launch.cwd = cwd.parent_path().string();
        }
    }
    if (!fs::is_directory(launch.cwd))
        throw Error("working directory unavailable");
    if (restore_id)
        launch.request = request_window(restore_id, restore_tab, reviewed);
    return -1;
} catch (const fs::filesystem_error &) {
    std::cerr << "temper: file or directory unavailable\n";
    return 1;
} catch (const Error &error) {
    std::cerr << "temper: " << error.what() << '\n';
    return 2;
}
} // namespace temper
