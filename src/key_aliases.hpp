#pragma once
#include <string>
#include <vector>

namespace temper {
// Exact Forge/Anvil config names, in fallback order. A binding under the
// Temper ID always wins, including an explicit unbind.
std::vector<std::string> aliases_for(const std::string &id);
} // namespace temper
