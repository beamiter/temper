#pragma once
#include <functional>
#include <gtk/gtk.h>
#include <memory>
#include <string>
#include <vector>

namespace temper {
namespace local {
class ProjectRoot;
}
// Capture the intended terminal when the menu opens. Invoke only after all
// local paths have been checked, and reject a stale target at that point.
using FilePathInsert = std::function<bool(const std::vector<std::string> &)>;
// If the current pane cannot open a notebook, fall back to a read-only preview.
GtkWidget *files_panel(const std::string &root, std::function<void(std::string)> open_directory,
                       std::function<bool(std::string)> open_notebook = {},
                       std::function<std::string()> current_directory = {}, bool writable = true,
                       std::function<void(std::string)> edit_file = {},
                       std::function<FilePathInsert()> capture_insert = {});
// On focus, follow a change of shell directory without losing the local
// navigation stack, file clipboard or a manually chosen browsing location.
void focus_file_location(GtkWidget *panel);
void follow_files(GtkWidget *panel, const std::string &cwd);
// The first read of a terminal-reported path requires confirmation.
// An ambiguous terminal token can name a file literally ending in ":2".
// Only use the reported position if that exact name does not exist.
void preview_file(GtkWindow *parent, const std::string &absolute_path, int line = 0, int column = 0,
                  const std::string &literal_suffix = {}, int last = 0);
// Explicit structured reference. Ask before reading, then select the
// requested range or a one-based character column if present.
void preview_reference(GtkWindow *parent, const std::string &absolute_path, int line, int column, int last,
                       std::shared_ptr<const local::ProjectRoot> root);
} // namespace temper
