#pragma once
#include <string>
#include <vector>

namespace temper {
// Preserve launcher symlink names, ignoring empty and relative PATH entries.
std::string find_cli_program(const std::string &name);
std::vector<std::string> agent_cli(const std::string &provider, bool resume);
} // namespace temper
