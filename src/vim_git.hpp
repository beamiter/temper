#pragma once
#include <cstddef>
#include <gio/gio.h>
#include <string>
#include <vector>

namespace temper::vim_git {
struct File {
    std::string path;  // literal, relative to the requested project folder
    char change = 'M'; // A, M, D, ? (untracked), ! (conflict)
};
struct Changes {
    std::string root, oid, notice;
    std::vector<File> files;
    bool capped = false;
    std::size_t skipped = 0;
};
struct Hunk {
    int line = 1; // first affected working-file line, one-based
    std::string summary, text;
};
struct Preview {
    std::string oid, text, notice;
    std::vector<Hunk> hunks;
    std::string work_hash{};
};

// Read-only, synchronous worker calls. Compare the selected local commit
// with regular files on disk. An unborn HEAD has an empty oid.
// Reuse Changes::oid as ref to keep the baseline fixed across previews.
Changes changes(const std::string &root, const std::string &ref = "HEAD", GCancellable *cancel = nullptr);
Preview preview(const std::string &root, const std::string &ref, const std::string &path,
                GCancellable *cancel = nullptr);
} // namespace temper::vim_git
