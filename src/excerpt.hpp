#pragma once
#include <string>
#include <vector>

namespace temper::local {
class ProjectRoot;
}

namespace temper::excerpt {
struct Segment {
    std::string path;
    int first{}, last{};
    std::string text;
    bool operator==(const Segment &) const = default;
};
// Absolute local paths, 1-based inclusive lines. UTF-8, CRLF treated as LF.
// Segment text has line separators between selected lines, no added final LF.
// Raw untrusted input must be checked before creating segments.
// Validation failures throw std::runtime_error with a user-facing reason.
std::string read(const std::string &path, const local::ProjectRoot *project = nullptr);
Segment select(const std::string &path, const std::string &source, int first, int last);
std::string link(const Segment &part);
std::string markdown(const Segment &part);
std::string anonymous(const Segment &part, int file_number);
using Collection = std::vector<Segment>;
struct Result {
    Collection items;
    std::string message, clipboard;
};
// Run off the UI thread. 0-9, a/i/l/w/n/g/u/z and y/x/r. A failure must
// leave both the caller's collection and the clipboard unchanged.
Result apply(const Collection &items, char key, const Segment *selection = nullptr);
} // namespace temper::excerpt
