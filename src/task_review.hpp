#pragma once
#include "task_diff.hpp"
#include "task_tree.hpp"
#include "tasks.hpp"
#include <optional>

namespace temper::task_review {
struct Workspace {
    std::string cwd, root, base;
    std::optional<task_tree::Plan> tree;
};
struct Evidence {
    TaskCheck check = TaskCheck::NotRun;
    std::string fingerprint;
    bool changed = false;
};

void approve(GtkWindow *parent, const std::string &cwd, const TaskDraft &draft,
             std::function<void(std::optional<task_tree::Plan>)> accept);
// Capture on a worker. An unavailable or replaced workspace cannot supply evidence.
task_diff::Snapshot inspect(const Workspace &workspace);
void changes(GtkWindow *parent, const std::string &name, Workspace workspace, Evidence evidence);
void retained(GtkWindow *parent, const std::string &cwd, OpenTaskShell open);
} // namespace temper::task_review
