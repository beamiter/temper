#pragma once
#include "project_search.hpp"

namespace temper::project_search {
// Read the project's tags file on a worker. An empty current path selects
// the entire project. Columns are one-based UTF-8 byte offsets, as in Vim.
Results symbols(const std::string &root, const std::string &current, GCancellable *cancel);
} // namespace temper::project_search
