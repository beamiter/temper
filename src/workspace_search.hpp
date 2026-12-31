#pragma once
#include <atomic>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace temper::workspace::search {
struct Filters {
    enum class Kind { All, Api, Cli, Task };
    std::string provider, project;
    Kind kind = Kind::All;
    bool attention{}, running{}, pinned{};

    unsigned count() const;
    std::string qualify(std::string query) const;
};
struct Query {
    std::string query, conversation; // Empty conversation searches all local history.
    std::optional<int64_t> before;
    bool include_archived = false;
    unsigned limit = 30;
};
struct Hit {
    std::string conversation, event_id, revision;
    std::optional<int64_t> message_sequence;
    std::string kind, title, provider, cwd, source, snippet;
    bool archived = false, truncated = false;
    bool same_anchor(const Hit &other) const;
};
struct Coverage {
    int64_t conversations{}, indexed_documents{}, pending_conversations{}, pending_messages{},
        external_documents{};
    bool provider_history_complete = false;
};
struct Page {
    std::vector<Hit> hits;
    std::optional<int64_t> next_before;
    Coverage coverage;
};
struct Document {
    std::string text;
    bool truncated = false;
};

// Worker only. Use hits from the current query. read() verifies the exact
// revision, source, sequence and truncation flag before returning any text.
Page fetch(const Query &query, const std::atomic_bool &cancelled);
Document read(const Hit &hit, const std::atomic_bool &cancelled);
} // namespace temper::workspace::search
