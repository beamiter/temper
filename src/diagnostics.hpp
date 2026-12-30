#pragma once
#include "window.hpp"

namespace temper {
void diagnostics(GtkWindow *win, const std::vector<std::unique_ptr<Tab>> &groups, Pane *active);
}
