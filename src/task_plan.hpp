#pragma once
#include <string>
#include <vector>

namespace temper {
struct TaskDraft {
    std::string name, command, check;
    bool isolated = false;
    bool operator==(const TaskDraft &) const = default;
};
using TaskPlan = std::vector<TaskDraft>;
bool valid_draft(const TaskDraft &draft);
std::vector<std::string> task_lists(const std::string &cwd);
TaskPlan load_task_plan(const std::string &cwd, const std::string &name);
void save_task_plan(const std::string &cwd, const std::string &name, const TaskPlan &tasks);
} // namespace temper
