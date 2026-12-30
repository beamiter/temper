#pragma once
#include "config.hpp"
#include <optional>

namespace temper {
// Only sessions started with Temper's --manage. Upstream JTerm has a
// separate coordinator and never participates in this lookup.
std::optional<int> managed_cli(int argc, char **argv, Launch &launch);
} // namespace temper
