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
enum class Decision { None, Complete, Accept };
struct Evidence {
    TaskCheck check = TaskCheck::NotRun;
    std::string fingerprint;
    bool changed = false;
    Decision decision = Decision::None;
    std::string accepted{};
};

void approve(GtkWindow *parent, const std::string &cwd, const TaskDraft &draft,
             std::function<void(std::optional<task_tree::Plan>)> accept);
// Capture on a worker. An unavailable or replaced workspace cannot supply evidence.
task_diff::Snapshot inspect(const Workspace &workspace);
void changes(GtkWindow *parent, const std::string &name, Workspace workspace, Evidence evidence,
             std::function<void(std::string)> accept = {},
             std::function<bool(const task_diff::Snapshot &)> capture = {});
void retained(GtkWindow *parent, const std::string &cwd, OpenTaskShell open);
} // namespace temper::task_review
