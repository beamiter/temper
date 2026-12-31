#pragma once
#include <gtk/gtk.h>
#include <string>
#include <vector>

namespace temper {
struct QuickItem {
    std::string value, kind, path, name, parent, location, host, scheme;
    int line = 0, column = 0, last = 0, port = 0;
    std::string literal_suffix;
};
std::vector<QuickItem> scan_items(std::string snapshot);
std::vector<QuickItem> filter_items(const std::vector<QuickItem> &items, std::string query);
std::string copy_items(const std::vector<QuickItem> &items, std::string field);
void quick_select(GtkWindow *parent, std::string snapshot, std::string cwd);
} // namespace temper
