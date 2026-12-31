#pragma once
#include <functional>
#include <gtk/gtk.h>
#include <map>
#include <memory>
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
bool workflow_matches(const Workflow &, const std::string &query);
std::string render_workflow(const Workflow &, const std::map<std::string, std::string> &values);
// Return an explanation on rejection. Only nullopt dismisses the form.
using WorkflowInsert = std::function<std::optional<std::string>(const std::string &)>;
class Terminal;
struct Pane;
WorkflowInsert workflow_target(std::weak_ptr<Terminal> source, std::function<Pane *()> current);
void workflow_form(GtkWindow *parent, Workflow workflow, WorkflowInsert insert);
void workflows(GtkWindow *parent, std::string query, WorkflowInsert insert);
} // namespace temper
