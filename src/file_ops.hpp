#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace temper::file_ops {
enum class Action { NewFile, NewFolder, Rename, Trash, Copy, Move };
struct Request {
    Action action;
    std::string source, destination;
    // A nonzero inode binds the operation to the item seen in the tree.
    // The parent is destination's directory, or source's directory for Trash.
    std::uint64_t device = 0, inode = 0, parent_device = 0, parent_inode = 0;
};

// Run on a worker. Empty on success, otherwise a user-facing English error.
std::string run(const Request &request) noexcept;

struct BatchResult {
    std::vector<Request> completed;
    std::vector<std::string> conflicts;
    std::string error;
    std::string summary;
};

// Only a verified final-name collision in a multi-item copy or move is
// skippable. Any other error stops before touching subsequent items.
BatchResult run_batch(const std::vector<Request> &jobs);
} // namespace temper::file_ops
