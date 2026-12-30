#pragma once
#include <functional>
#include <gtk/gtk.h>
#include <string>

namespace temper {
// On the GTK thread, refresh a dedicated footer label. Empty cwd disables
// probing and clears the label immediately, even with a lookup in flight.
void git_status(GtkWidget *label, const std::string &cwd);

// Request a single HEAD observation from the GTK thread. A missing branch,
// saturated queue, cancelled request or destroyed owner produces no callback.
void request_card_branch(GObject *owner, const std::string &cwd, std::function<void(std::string)> apply);
void cancel_card_branches(GObject *owner);

struct Pane;
void set_card_branch_privacy(Pane *pane, bool hidden);
} // namespace temper
