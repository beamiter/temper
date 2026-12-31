#pragma once
#include "task_review.hpp"
#include <cstdint>

namespace temper::task_history {
// History is a snapshot of an outcome. It never contains an executable
// command, shell output, a material draft, or a reusable approval.
struct Record {
    std::string id, name; // UUID assigned when creating the draft
    TaskPhase phase = TaskPhase::Passed;
    TaskCheck check = TaskCheck::NotRun;
    unsigned attempts = 0;
    bool changed = false, isolated = false;
    std::string root, base, branch, path; // path is the isolated worktree root, if known
    std::string fingerprint, accepted;
    int64_t saved = 0;        // microseconds since epoch, assigned on save
    std::string directory_id; // device/inode identity of the original queue directory
    bool operator==(const Record &) const = default;
};
// Private, bounded per-directory records. Throw std::runtime_error on failure.
// save requires a new UUID or the last timestamp for that exact record.
Record save(const std::string &cwd, const Record &record);
std::vector<Record> list(const std::string &cwd);
void erase(const std::string &cwd, const Record &record);
std::string directory_id(const std::string &cwd);

// A snapshot goes to save only on confirmation. Returning the stored version
// lets a later explicit save use its timestamp.
void confirm(GtkWindow *parent, const std::string &cwd, Record record,
             std::function<void(const Record &)> stored);
void browser(GtkWindow *parent, const std::string &cwd);
} // namespace temper::task_history
