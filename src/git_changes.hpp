#pragma once
#include <gtk/gtk.h>
#include <memory>
#include <optional>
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
struct Edit;
struct Preview {
    std::string text, notice;
    std::vector<int> hunks; // zero-based header lines in the displayed text
    size_t added{}, removed{};
    std::shared_ptr<const Edit> edit;
};

// Synchronous readers. The dialog invokes both on worker threads.
Status status(const std::string &cwd);
Preview preview(const std::string &root, const std::string &head, const File &file);
// Change the index only. nullopt selects the entire reviewed file, otherwise one zero-based hunk.
// An empty result denotes success. Run off the GTK thread after explicit confirmation.
std::string apply(const std::shared_ptr<const Edit> &edit, std::optional<size_t> hunk);
} // namespace git_view
} // namespace temper
