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
    };
    struct Hit {
        std::size_t document;
        int begin, end; // GtkTextIter character offsets, not byte positions
    };

    explicit SearchPreview(const std::vector<Block> &blocks);
    const std::vector<Document> &documents() const { return fields; }
    const std::vector<Hit> &hits() const { return results; }
    std::size_t missing() const { return missing_outputs; }
    std::string find(const std::string &query, bool regex, bool exact);

  private:
    std::vector<Document> fields;
    std::vector<Hit> results;
    std::size_t missing_outputs = 0;
    bool oversized = false;
};
} // namespace temper
