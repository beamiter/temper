#pragma once
#include <gtk/gtk.h>
#include <string>

namespace temper {
// On the GTK thread, refresh a dedicated footer label. Empty cwd disables
// probing and clears the label immediately, even with a lookup in flight.
void git_status(GtkWidget *label, const std::string &cwd);
} // namespace temper
