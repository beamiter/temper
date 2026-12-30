#pragma once
#include <cstddef>
#include <string>

namespace temper::task_diff {
struct Snapshot {
    std::string root, base, head, patch, fingerprint, notice;
    std::size_t files = 0, added = 0, removed = 0;
    bool complete = false;
};

// Read only the repository and current commit. No file enumeration.
Snapshot baseline(const std::string &cwd);
// Run on a worker. Only compare fingerprints of complete snapshots.
Snapshot inspect(const std::string &cwd, const std::string &base = {});
} // namespace temper::task_diff
