#pragma once
#include <cstdint>
#include <gtk/gtk.h>
#include <memory>
#include <string>

namespace temper {
class EvaChannel;
// Bind a task queue to the active pane once. A different project, pane or
// connection must never inherit a task's material drafts.
std::shared_ptr<EvaChannel> eva_materials_channel(GtkWidget *workspace);
enum class EvaPanel { Ask, Project, Memory, Plans, Inbox, Watch, Provider, PauseCloud };
// Return an explanation for the command palette if the panel is unavailable.
std::string open_eva_panel(GtkWidget *workspace, EvaPanel panel, std::string draft = {});
// Only the lifecycle of an explicitly watched command reaches the coordinator.
void eva_command_finished(GtkWidget *workspace, GtkWidget *pane, std::uint64_t sequence, int status,
                          bool allow);
} // namespace temper
