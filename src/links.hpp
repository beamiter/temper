#pragma once

#include <gtk/gtk.h>
#include <memory>

namespace temper {
class Terminal;
void install_links(GtkWindow *parent, std::shared_ptr<Terminal> term, bool local);
} // namespace temper
