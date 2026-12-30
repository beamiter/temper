#pragma once
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace temper::agent {
struct Reply {
    std::string command, message;
};

std::optional<Reply> parse(std::string_view json);
bool valid_command(std::string_view command);
std::string warning(std::string_view command);

// Every edit or rejection invalidates all previous confirmation dialogs.
class Proposal {
    std::uint64_t revision = 0;
    std::string command;
    bool pending = false;

  public:
    struct Review {
        std::uint64_t revision;
        std::string command;
    };
    void offer(const std::string &text);
    void edit(const std::string &text);
    void reject();
    std::optional<Review> review() const;
    bool consume(const Review &approved, bool ready);
};

// Commands never feed Enter into a potentially occupied terminal edit buffer.
class Execution {
    int child = 0, fd = -1;
    unsigned timer = 0;
    std::int64_t deadline = 0;
    std::string output;
    bool clipped = false;
    using Callback = std::function<void(std::string, std::string)>;
    Callback complete;
    void drain();
    bool poll();
    void finish(std::string reason);

  public:
    Execution() = default;
    Execution(const Execution &) = delete;
    Execution &operator=(const Execution &) = delete;
    ~Execution();
    bool running() const { return child != 0; }
    void stop();
    void start(const std::string &directory, const std::string &command, Callback callback);
};
} // namespace temper::agent
