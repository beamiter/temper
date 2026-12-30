#pragma once
#include <cstddef>
#include <gtk/gtk.h>
#include <string>
#include <vector>

namespace temper::git_history {
struct Commit {
    std::string id, summary, author, date;
};
struct History {
    std::string root, head, notice;
    std::vector<Commit> items;
    bool capped = false;
};
struct Detail {
    std::string text, notice;
    std::size_t files = 0, added = 0, removed = 0;
};

// Read only local Git objects, on worker threads. Paths are literal and relative
// to the repository root. Details require a full commit ID reachable from HEAD.
// Both patches and line attribution use first parents, with no rename following.
History log(const std::string &cwd, const std::string &query = {}, const std::string &path = {});
Detail patch(const std::string &root, const std::string &id, const std::string &path = {});
Detail blame(const std::string &root, const std::string &id, const std::string &path);
void show(GtkWindow *parent, const std::string &cwd, const std::string &query = {},
          const std::string &path = {});
} // namespace temper::git_history
