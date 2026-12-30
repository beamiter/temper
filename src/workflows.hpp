#pragma once
#include <functional>
#include <gtk/gtk.h>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace temper {
struct WorkflowArg {
    std::string name, description;
    std::optional<std::string> initial;
};
struct Workflow {
    std::string name, description, command, shell, source;
    std::vector<std::string> tags;
    std::vector<WorkflowArg> args;
};
struct WorkflowLibrary {
    std::vector<Workflow> entries;
    size_t skipped = 0;
    std::string first_error;
};
WorkflowLibrary discover_workflows();
std::string render_workflow(const Workflow &, const std::map<std::string, std::string> &values);
void workflows(GtkWindow *parent, std::string query, std::function<void(std::string)> paste);
} // namespace temper
