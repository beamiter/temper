#pragma once
#include <functional>
#include <gtk/gtk.h>
#include <optional>
#include <string>
#include <string_view>

namespace temper {
struct BuildLocation {
    std::string path;
    int line, column;
};

std::optional<BuildLocation> build_location(const std::string &root, std::string_view message);
void build_dialog(GtkWindow *parent, const std::string &root,
                  std::function<bool(const BuildLocation &)> jump);
} // namespace temper
