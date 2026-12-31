#pragma once
#include <functional>
#include <gtk/gtk.h>
#include <string>
#include <vector>

namespace temper {
// Only the anonymous preorder layout reaches this dialog.
enum class SavedSplit { Pane, Columns, Rows };
struct SavedPage {
    bool active = false;
    std::vector<SavedSplit> nodes;
};
struct SavedWindow {
    unsigned id = 0;
    std::string revision, modified;
    std::vector<SavedPage> pages;
};
using SavedList = std::function<std::vector<SavedWindow>()>;
// Zero keeps the saved selection. Otherwise the tab number is one-based.
// Return an empty string on success or a user-facing explanation on failure.
using SavedStart = std::function<std::string(const SavedWindow &, unsigned)>;
GtkWindow *saved_windows_dialog(GtkWindow *parent, SavedList list, SavedStart start,
                                std::function<void()> import_layout);
} // namespace temper
