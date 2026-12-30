#pragma once
#include "config.hpp"
#include <functional>
#include <gtk/gtk.h>
#include <optional>

namespace temper {
// Only sessions started with Temper's --manage. Upstream JTerm has a
// separate coordinator and never participates in this lookup.
std::optional<int> managed_cli(int argc, char **argv, Launch &launch);
void choose_managed(GtkWindow *parent, std::string filter,
                    std::function<void(std::vector<std::string>)> attach);
} // namespace temper
