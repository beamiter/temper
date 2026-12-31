#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace temper::workspace {
struct Mission {
    struct Repository {
        std::string name, path;
        unsigned runs = 0;
    };
    std::string id, title, goal, environment;
    int64_t revision = 0;
    std::vector<Repository> repositories;
};

struct Task {
    std::string project, conversation, task_id, run_id;
    int64_t project_revision = 0, source_sequence = 0;
    std::string repository = {}; // Optional mission label, never a substitute for the native cwd.
    bool operator==(const Task &) const = default;
};
struct Material {
    std::string id, kind, label, text;
    std::string conversation, event_id, revision;
    bool truncated = false;
    bool operator==(const Material &) const = default;
};
struct Context {
    Task task;
    std::string cwd;
    int64_t revision = 0;
    std::array<std::string, 4> notes;
    std::vector<Material> materials;
    bool operator==(const Context &) const = default;
};
// Worker calls only. The first ReadContext is provisional. Only a matching
// ReadReviewedContext can supply display data or confirm an existing preview.
std::vector<Mission> list_missions(const std::atomic_bool &cancelled);
std::vector<Task> list_tasks(const std::string &project, const std::atomic_bool &cancelled,
                             int64_t expected_revision = 0);
Context load_context(const Task &task, const std::atomic_bool &cancelled);
void verify_context(const Context &before, const std::atomic_bool &cancelled);
} // namespace temper::workspace
