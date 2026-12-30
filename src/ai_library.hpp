#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace temper::chats {
using Messages = std::vector<std::pair<std::string, std::string>>;

struct Chat {
    std::string id, title;
    Messages messages;
    bool archived = false;
    std::int64_t modified = 0;

    bool matches(const std::string &query) const;
};

// Opening the library has no side effects. Only explicit Save, Archive and
// Delete operations write to the user's local state.
std::vector<Chat> list();
void save(Chat &chat);
void erase(const Chat &chat);
std::string redact(const std::string &text);
std::string initial_title(const Messages &messages);
} // namespace temper::chats
