#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace temper::vim {
// Values 1–8 are also the fixed source IDs used by the Vim bridge.
enum class Source {
    None,
    Quickfix,
    Buffers,
    Windows,
    Problems,
    Edits,
    Recent,
    FileIssues,
    Document,
    Workspace,
    GitHunks,
    Related
};

struct Target {
    std::string path, text;
    int line = 0, column = 0;
    // Vim keeps the actual list ID, changedtick, index and buffer/window ID.
    // Filtering and sorting must preserve this opaque pair.
    unsigned snapshot = 0, slot = 0;
};

struct Choices {
    std::vector<Target> items;
    std::string error{};
    bool capped = false;
    size_t skipped = 0;
};

struct Shortcut {
    std::string title, id, chord, status;
};

struct Peek {
    std::string error;
    int first = 0, line = 0;
    bool modified = false;
    std::vector<std::string> lines{};
};
Peek decode_peek(int line, std::string_view data);

struct Picker {
    std::function<void(Source, std::function<void(Choices)>)> load;
    std::function<bool(const Target &)> select;
    std::vector<Shortcut> shortcuts{};
    std::function<void(const Target &, std::function<void(Peek)>)> peek{};
};

Source source(char prefix);
const char *source_name(Source kind);
Choices decode_choices(unsigned snapshot, std::string_view payload);
void project_only(const std::string &root, Choices &choices);
std::vector<size_t> filter_choices(const Choices &choices, const std::string &root, std::string query);
} // namespace temper::vim
