#pragma once
#include "history.hpp"

namespace temper {
// A preview contains only copied, displayable fields. It never retains a
// terminal, references into a pane's history, or a native selection.
class SearchPreview {
  public:
    struct Document {
        std::uint64_t id;
        bool output;
        bool truncated;
        std::string text;
        std::vector<bool> unsafe_lines{};
        bool private_record = false;
    };
    struct Hit {
        std::size_t document;
        int begin, end;                // GtkTextIter character offsets, not byte positions
        std::size_t line, first, last; // zero-based line and its byte range in Document::text
    };
    enum class Scope { all, command, output };
    enum class Slice { line, matches, context };
    struct Excerpt {
        std::string text, error;
        int lines = 0, before = 0;
        bool omitted = false;
    };

    explicit SearchPreview(const std::vector<Block> &blocks);
    const std::vector<Document> &documents() const { return fields; }
    const std::vector<Hit> &hits() const { return results; }
    std::size_t missing() const { return missing_outputs; }
    std::string find(const std::string &query, bool regex, bool exact, Scope scope = Scope::all,
                     bool first_per_block = false, bool newest_first = false);
    // Recheck a frozen hit against the live pane before navigating or pinning.
    int resolve(std::size_t current, const std::vector<Block> &blocks) const;
    Excerpt extract(std::size_t current, Slice slice) const;

  private:
    std::vector<Document> fields;
    std::vector<std::size_t> boundaries{0}; // Field offsets of consecutive nonempty blocks.
    std::vector<std::string> fingerprints;
    std::vector<Hit> results;
    std::size_t missing_outputs = 0;
    bool oversized = false;
};
} // namespace temper
