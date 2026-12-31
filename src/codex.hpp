#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace temper::codex {
// All records are scoped to one project directory. Do not display paths or
// fetch any file contents as a side effect of parsing the conversation.
struct Thread {
    std::string id, title;
    std::int64_t updated = 0;
};
struct Page {
    std::vector<Thread> threads;
    std::string next;
};
struct Message {
    std::string id, turn, role, text;
    std::vector<std::string> paths;
    std::string status;
    bool complete = false; // Full fileChange evidence eligible for review across refresh.
};
struct Conversation {
    Thread thread;
    std::vector<Message> messages;
    bool truncated = false;
};

struct Mention {
    std::size_t message; // index in Conversation::messages
    int line = 0, column = 0, last = 0;
    bool operator==(const Mention &) const = default;
};
struct File {
    std::string path;              // project-relative
    std::vector<Mention> mentions; // oldest to newest
};
struct Index {
    std::vector<File> files; // newest mention first
    bool truncated = false;
};
Index index_files(const std::string &project, const std::vector<Message> &messages);
std::string location(const Mention &mention); // empty, :123, :123:4 or :123-128

// Parse the JSON-RPC result value. Reject a mismatched project or thread.
Page parse_list(std::string_view json, const std::string &project);
Conversation parse_read(std::string_view json, const std::string &project, const std::string &id);

// Blocking, called on a worker. Throws std::runtime_error on failure.
// A fresh app-server process handles one request. No turns or approvals.
std::string request(const std::string &project, const std::string &thread_id, const std::string &cursor,
                    const std::atomic_bool &cancelled);
} // namespace temper::codex
