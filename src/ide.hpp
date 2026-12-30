#pragma once
#include "terminal.hpp"

#include <vector>

namespace temper {
void ide_native(const std::shared_ptr<Terminal> &term, GtkOverlay *surface, std::vector<std::string> &argv);
GtkWidget *ide_toolbar(std::shared_ptr<Terminal> term, GtkWindow *parent, std::function<void()> changes);
GtkWidget *vim_language_menu(const std::shared_ptr<Terminal> &term, GtkWindow *parent, GtkWidget *status);
} // namespace temper
