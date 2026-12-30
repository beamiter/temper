#pragma once
#include "task_plan.hpp"
#include <functional>
#include <gtk/gtk.h>
#include <memory>
#include <string>

namespace temper {
class EvaChannel;
// The directory descriptor is borrowed for the duration of the callback.
using OpenTaskShell = std::function<void(const std::string &, int)>;
void tasks(GtkWindow *parent, std::string cwd, OpenTaskShell open = {},
           std::shared_ptr<EvaChannel> channel = {});
enum class TaskPhase { Draft, Ready, Running, Checking, Passed, Failed, Skipped, Stopped };
enum class TaskCheck { NotRun, Running, Passed, Failed, Cancelled, Inconclusive };
using TaskObserver = std::function<void(TaskPhase, TaskCheck)>;
// Open a new, idle queue. Only the initial draft is linked to this observer.
bool queue_task_draft(GtkWindow *parent, std::string cwd, TaskDraft draft, TaskObserver observer,
                      std::shared_ptr<EvaChannel> channel = {});
} // namespace temper
