#pragma once
#include <gtk/gtk.h>
#include <string>
#include <vector>

namespace temper {
// Open only for an explicitly selected local, non-private project.
void git_changes(GtkWindow *parent, const std::string &cwd);

namespace git_view {
enum class Area { conflict, staged, unstaged, untracked };
struct File {
    Area area;
    std::string path;
    char change;
    bool operator==(const File &) const = default;
};
struct Status {
    std::string root, head, notice;
    std::vector<File> files;
};
struct Preview {
    std::string text, notice;
    std::vector<int> hunks; // zero-based header lines in the displayed text
    size_t added{}, removed{};
};

// Synchronous readers. The dialog invokes both on worker threads.
Status status(const std::string &cwd);
Preview preview(const std::string &root, const std::string &head, const File &file);
} // namespace git_view
} // namespace temper
