#pragma once
#include "git_history.hpp"

namespace temper::excerpt {
struct Comparison {
    std::string root, path, head;
    git_history::Detail detail;
};
// Worker thread only. Literal tracked paths, raw file bytes vs HEAD, or
// first-parent line attribution from HEAD. Invalid inputs throw runtime_error.
Comparison compare(const std::string &absolute, bool blame);
} // namespace temper::excerpt
