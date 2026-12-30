#pragma once
#include <functional>
#include <gtk/gtk.h>
#include <string>

namespace temper {
// If the current pane cannot open a notebook, fall back to a read-only preview.
GtkWidget *files_panel(const std::string &root, std::function<void(std::string)> open_directory,
                       std::function<bool(std::string)> open_notebook = {});
// The first read of a terminal-reported path requires confirmation.
void preview_file(GtkWindow *parent, const std::string &absolute_path, int line = 1, int column = 0);
} // namespace temper
