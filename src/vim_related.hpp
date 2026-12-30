#pragma once
#include "project_search.hpp"

namespace temper::project_search {
// Rank related filenames from a project index. No filesystem access.
// The opener still checks the selected path and editor state on activation.
Results related_files(const std::string &root, const std::string &current, const Results &index);
} // namespace temper::project_search
