#pragma once
#include <memory>
#include <string>
#include <vector>

namespace temper::task_tree {
struct Identity;
struct Plan {
    std::string root, base, branch, path, cwd;
    std::shared_ptr<const Identity> identity;
};

// Planning is read-only. Keep the updated Plan after creation for all subsequent checks.
// Failures throw std::runtime_error. No operation removes a worktree or resets a branch.
Plan plan(const std::string &cwd);
// Return at most 48 retained worktrees for review, newest baseline first.
// These Plans have no execution approval. Only validate() and directory_fd() apply.
std::vector<Plan> retained(const std::string &cwd);
void create(Plan &plan);
void validate_source(const Plan &plan);
void validate_start(const Plan &plan);
void validate(const Plan &plan);
// Borrowed O_PATH descriptor for spawning after validation. Keep the Plan alive.
int directory_fd(const Plan &plan);
} // namespace temper::task_tree
