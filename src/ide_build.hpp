#pragma once
#include "project_search.hpp"
#include <functional>
#include <gtk/gtk.h>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace temper {
struct BuildLocation {
    std::string path;
    int line, column;
    std::string snippet;
};
struct BuildDiagnostics {
    std::vector<BuildLocation> items;
    bool truncated = false;
};

std::optional<BuildLocation> build_location(const std::string &root, std::string_view message);
BuildDiagnostics build_diagnostics(const std::string &root, std::string_view log, bool clipped = false);
void build_dialog(GtkWindow *parent, const std::string &root, std::function<bool(const BuildLocation &)> jump,
                  std::function<bool(const std::vector<project_search::Match> &)> publish = {});
} // namespace temper
