#pragma once
#include "git_changes.hpp"
#include <git2.h>
#include <sys/types.h>

namespace temper::git_view {
// Keep original bytes and coordinates together. The GTK text can have escaped
// characters, shortened headers and "no newline" markers and is never a patch.
struct Edit {
    struct Range {
        int start, lines;
        bool operator==(const Range &) const = default;
    };
    struct Hunk {
        Range old_lines, new_lines;
        bool operator==(const Hunk &) const = default;
    };
    File file;
    std::string root, head, commit, index, index_id;
    dev_t device{};
    ino_t inode{};
    unsigned old_mode{}, new_mode{};
    std::string before, after;
    std::vector<Hunk> hunks;
    bool operator==(const Edit &) const = default;
};
void prepare_edit(Preview &out, git_repository *repo, const git_diff_delta &delta, Edit edit);
} // namespace temper::git_view
