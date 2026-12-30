#pragma once
#include <optional>
#include <string>
#include <vector>

namespace temper::ssh_profile {
struct Profile {
    std::string name, target, port;
    bool multiplex = false, reconnect = false;
};

// The picker appends literal OpenSSH aliases. Indexed actions refer only to
// the original, one-based TOML slots, never to entries in that filtered list.
std::vector<Profile> picker(const std::string &config, const std::string &aliases);
std::optional<Profile> indexed(const std::string &config, unsigned slot);
} // namespace temper::ssh_profile
