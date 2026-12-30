#pragma once
#include <cstdint>
#include <gtk/gtk.h>
#include <string>

namespace temper {
enum class EvaPanel { Ask, Project, Memory, Plans, Inbox, Watch, Provider, PauseCloud };
// Return an explanation for the command palette if the panel is unavailable.
std::string open_eva_panel(GtkWidget *workspace, EvaPanel panel, std::string draft = {});
// Only the lifecycle of an explicitly watched command reaches the coordinator.
void eva_command_finished(GtkWidget *workspace, GtkWidget *pane, std::uint64_t sequence, int status,
                          bool allow);
} // namespace temper
