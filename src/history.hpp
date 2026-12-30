#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace temper {
struct Block {
    std::string command, output, cwd;
    int status = -1;
    std::int64_t end_ms = 0, duration_ms = 0;
    std::uint64_t id = 0;
    bool output_available = true, output_truncated = false;
    bool pinned = false;
    // This follows the record even after the tab leaves private mode.
    bool private_record = false;
    // One local HEAD observation after completion, never written to history.
    std::string branch{};
};

bool is_interrupted(int status);
bool is_failure(int status);
bool safe_history_text(std::string_view text);
std::string relative_age(std::int64_t end_ms, std::int64_t now_ms);
bool match_history(const Block &, std::string_view query, std::int64_t now_ms);

// A command index, never a transcript. Empty paths disable persistence.
// Readers see each command once, in order of most recent completion.
class History {
  public:
    explicit History(std::string path);
    void append(const Block &);
    std::vector<Block> load(std::size_t limit = 500) const;
    void clear();

  private:
    std::string path_;
};
} // namespace temper
