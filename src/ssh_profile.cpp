#include "ssh_profile.hpp"
#include "history.hpp"
#include "sftp.hpp"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <toml++/toml.h>

namespace temper::ssh_profile {
namespace {
using std::string;
bool small_file(const string &path) {
    std::error_code ec;
    return std::filesystem::is_regular_file(path, ec) &&
           std::filesystem::file_size(path, ec) <= 4 * 1024 * 1024;
}

std::optional<Profile> parse(const toml::table &profile, bool direct) {
    for (auto field : {"host", "name", "user"})
        if (profile.contains(field) && !profile[field].is_string())
            return {};
    for (auto field : {"docker", "multiplex", "reconnect"})
        if (profile.contains(field) && !profile[field].is_boolean())
            return {};
    if (profile["docker"].value_or(false))
        return {};
    if (direct) {
        // Direct actions have no review dialog. Do not silently substitute
        // a plain SSH login for a remote command, deployment or other option.
        for (const auto &[key, value] : profile) {
            auto name = key.str();
            if (name == "deploy" && value.value_or(string{}) == "off")
                continue;
            if (name != "host" && name != "name" && name != "user" && name != "ssh_args" &&
                name != "multiplex" && name != "reconnect" && name != "docker")
                return {};
        }
    }
    auto target = profile["host"].value_or(string{});
    auto name = profile["name"].value_or(target);
    if (name.size() > 4096 || !safe_history_text(name) || name.find_first_not_of(' ') == string::npos)
        return {};
    if (auto user = profile["user"].value<string>())
        target = *user + "@" + target;
    string port;
    // Only support an explicit port. Arbitrary SSH options can execute
    // local programs, so never forward them or silently discard them.
    if (profile.contains("ssh_args") && !profile["ssh_args"].is_array())
        return {};
    if (auto *args = profile["ssh_args"].as_array(); args && !args->empty()) {
        if (args->size() != 2 || (*args)[0].value_or(string{}) != "-p")
            return {};
        port = (*args)[1].value_or(string{});
        if (port.empty() || port.size() > 5)
            return {};
    }
    if (!sftp::root_uri(target, port))
        return {};
    bool multiplex = profile["multiplex"].value_or(false);
    bool reconnect = profile["reconnect"].value_or(false);
    if (direct && reconnect && !multiplex)
        return {};
    return Profile{name, target, port, multiplex, multiplex && reconnect};
}

toml::table settings(const string &path) {
    if (small_file(path))
        try {
            return toml::parse_file(path);
        } catch (const toml::parse_error &) {
            // The main configuration loader already reports invalid TOML.
        }
    return {};
}
} // namespace

std::optional<Profile> indexed(const string &path, unsigned slot) {
    if (slot < 1 || slot > 9)
        return {};
    auto table = settings(path);
    auto *host = table["remote_hosts"][size_t(slot - 1)].as_table();
    return host ? parse(*host, true) : std::nullopt;
}

std::vector<Profile> picker(const string &path, const string &config) {
    std::vector<Profile> entries;
    auto table = settings(path);
    if (auto *profiles = table["remote_hosts"].as_array())
        for (auto &node : *profiles) {
            if (entries.size() >= 512)
                break;
            if (auto *host = node.as_table())
                if (auto item = parse(*host, false))
                    entries.push_back(std::move(*item));
        }
    // Read literal Host names without evaluating Match exec, Include, etc.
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
            if (sftp::root_uri(alias, {}) && alias.find('@') == string::npos && unique.insert(alias).second)
                entries.push_back({alias, alias, {}});
        }
    }
    return entries;
}
} // namespace temper::ssh_profile
