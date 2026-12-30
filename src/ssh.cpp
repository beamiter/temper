#include "window.hpp"
#include <algorithm>
#include <arpa/inet.h>
#include <charconv>
#include <fstream>
#include <sstream>
#include <toml++/toml.h>

namespace temper {
namespace {
using namespace ui;
using std::string;
using std::string_view;

bool valid_port(const string &port) {
    if (port.empty())
        return true;
    unsigned value = 0;
    auto result = std::from_chars(port.data(), port.data() + port.size(), value);
    return result.ec == std::errc{} && result.ptr == port.data() + port.size() && value && value <= 65535;
}

bool valid_target(string_view text) {
    auto token = [](string_view s) {
        return !s.empty() && s.front() != '-' && std::ranges::all_of(s, [](unsigned char c) {
            return g_ascii_isalnum(c) || c == '_' || c == '-' || c == '.';
        });
    };
    if (text.size() > 512 || text.find(char{}) != string_view::npos)
        return false;
    const auto at = text.find('@');
    if (at != string_view::npos) {
        if (!token(text.substr(0, at)))
            return false;
        text.remove_prefix(at + 1);
    }
    if (text.find(':') == string_view::npos)
        return token(text);
    in6_addr addr{};
    return inet_pton(AF_INET6, string(text).c_str(), &addr) == 1;
}

struct Host {
    string name, target, port;
};
bool small_file(const string &path) {
    std::error_code ec;
    return std::filesystem::is_regular_file(path, ec) &&
           std::filesystem::file_size(path, ec) <= 4 * 1024 * 1024;
}

std::vector<Host> hosts(const string &path) {
    std::vector<Host> entries;
    // Only support an explicit port from ssh_args. Arbitrary options can
    // execute local programs, so never forward them or silently discard them.
    if (small_file(path))
        try {
            auto settings = toml::parse_file(path);
            if (auto *profiles = settings["remote_hosts"].as_array()) {
                for (auto &node : *profiles) {
                    if (!node.is_table())
                        continue;
                    auto &profile = *node.as_table();
                    if (entries.size() >= 512)
                        break;
                    if (profile["docker"].value_or(false))
                        continue;
                    auto target = profile["host"].value_or(string{});
                    auto user = profile["user"].value_or(string{});
                    auto name = profile["name"].value_or(target);
                    if (!user.empty())
                        target = user + "@" + target;
                    if (!valid_target(target) || !safe_history_text(name))
                        continue;
                    string port;
                    if (auto *args = profile["ssh_args"].as_array(); args && !args->empty()) {
                        if (args->size() != 2 || (*args)[0].value_or(string{}) != "-p")
                            continue;
                        port = (*args)[1].value_or(string{});
                        if (port.empty() || !valid_port(port))
                            continue;
                    }
                    entries.push_back({name, target, port});
                }
            }
        } catch (const toml::parse_error &) {
            // The main configuration loader already reports invalid TOML.
        }

    // Read literal Host names without evaluating Match exec, Include, etc.
    const auto config = string(g_get_home_dir()) + "/.ssh/config";
    if (!small_file(config))
        return entries;
    std::ifstream f(config);
    std::set<string> unique;
    for (string line; entries.size() < 512 && std::getline(f, line);) {
        line.resize(std::min(line.size(), line.find('#')));
        std::replace(line.begin(), line.end(), '=', ' ');
        std::istringstream input(line);
        string key, alias;
        if (!(input >> key) || g_ascii_strcasecmp(key.c_str(), "host"))
            continue;
        while (entries.size() < 512 && input >> alias) {
            if (alias.size() > 1 && alias.front() == '"' && alias.back() == '"')
                alias = alias.substr(1, alias.size() - 2);
            if (valid_target(alias) && alias.find('@') == string::npos && unique.insert(alias).second)
                entries.push_back({alias, alias, {}});
        }
    }
    return entries;
}
} // namespace

void Window::ssh() {
    if (launch.safe)
        return notify("SSH is unavailable in safe mode");
    auto *body = pad(column(12), 18);
    auto *d = dialog(win, "Connect over SSH", 480, 420, body);
    auto *fields = add(body, row());
    auto *target = add(fields, expand(gtk_entry_new()));
    gtk_entry_set_placeholder_text(GTK_ENTRY(target), "[user@]host or SSH alias");
    gtk_entry_set_max_length(GTK_ENTRY(target), 512);
    auto *port = add(fields, gtk_entry_new());
    gtk_entry_set_placeholder_text(GTK_ENTRY(port), "Port");
    gtk_entry_set_input_purpose(GTK_ENTRY(port), GTK_INPUT_PURPOSE_DIGITS);
    gtk_editable_set_width_chars(GTK_EDITABLE(port), 7);
    auto *hint = add(body, label("Leave the port blank to use your OpenSSH settings.", "muted"));
    auto *filter = add(body, gtk_search_entry_new());
    gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(filter), "Find a profile or SSH alias");
    auto *list = column(4);
    add(body, scroll(list));
    auto items = hosts(launch.config);
    if (items.empty())
        add(list, label("No profiles in config.toml or aliases in ~/.ssh/config", "muted"));
    for (const auto &item : items) {
        auto title = item.name;
        if (item.name != item.target)
            title += "    " + item.target;
        if (!item.port.empty())
            title += "    ·    " + item.port;
        auto *select =
            add(list, styled(button("",
                                    [item, target, port] {
                                        gtk_editable_set_text(GTK_EDITABLE(target), item.target.c_str());
                                        gtk_editable_set_text(GTK_EDITABLE(port), item.port.c_str());
                                        gtk_widget_grab_focus(target);
                                    }),
                             "flat"));
        gtk_button_set_child(GTK_BUTTON(select), label(title));
    }
    connect(filter, "changed", [filter, list] {
        auto query = take(g_utf8_casefold(gtk_editable_get_text(GTK_EDITABLE(filter)), -1));
        for (auto *w = gtk_widget_get_first_child(list); w; w = gtk_widget_get_next_sibling(w)) {
            if (!GTK_IS_BUTTON(w))
                continue;
            auto title = gtk_label_get_text(GTK_LABEL(gtk_button_get_child(GTK_BUTTON(w))));
            visible(w, take(g_utf8_casefold(title, -1)).find(query) != string::npos);
        }
    });
    auto accept = [this, d, target, port, hint] {
        string address = gtk_editable_get_text(GTK_EDITABLE(target));
        string number = gtk_editable_get_text(GTK_EDITABLE(port));
        if (!valid_target(address))
            return gtk_label_set_text(GTK_LABEL(hint), "Enter [user@]host, an alias, or an IPv6 address.");
        if (!valid_port(number))
            return gtk_label_set_text(GTK_LABEL(hint), "Enter a port from 1 to 65535 or leave it blank.");
        auto ssh_path = take(g_find_program_in_path("ssh"));
        if (ssh_path.empty())
            return gtk_label_set_text(GTK_LABEL(hint), "Install the OpenSSH client to connect.");
        Strings args{ssh_path};
        if (!number.empty())
            args.insert(args.end(), {"-p", number});
        args.insert(args.end(), {"--", address});
        gtk_window_destroy(d);
        if (!closing && active())
            new_tab("shell", cwd(), std::move(args));
    };
    connect(target, "activate", accept);
    connect(port, "activate", accept);
    add(body, styled(button("Connect in new tab", accept), "suggested-action"));
    gtk_window_present(d);
    gtk_widget_grab_focus(target);
}
} // namespace temper
