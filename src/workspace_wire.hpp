#pragma once
#include <atomic>
#include <string>

namespace temper::workspace {
// Worker only. One read-only command on an existing private local host.
// Returns the first UTF-8 frame without LF. The caller checks the reply.
std::string request(const std::string &command_json, const std::atomic_bool &cancelled);
} // namespace temper::workspace
