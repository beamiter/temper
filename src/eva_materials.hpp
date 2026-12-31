#pragma once
#include "eva_channel.hpp"
#include <array>
#include <string_view>

namespace temper::workspace {
struct Context;
}

namespace temper::materials {
constexpr size_t max_bytes = 65536, max_items = 16;
inline constexpr std::array kinds{"Note", "FileExcerpt", "Diff", "Log", "ConversationExcerpt"};
inline constexpr std::array fields{"goal", "completed", "remaining", "constraints"};
struct Item {
    std::string kind, label, text;
    bool truncated = false;
    std::string display_kind() const;
    bool operator==(const Item &) const = default;
};
struct Packet {
    std::string project, conversation;
    int64_t revision = 1;
    std::array<std::string, 4> notes{};
    std::vector<Item> items;
    size_t bytes() const;
    std::string encode() const;
    std::string preview() const;
    static Packet decode(const std::string &data, const std::string &project);
    bool operator==(const Packet &) const = default;
};
// Local project/task drafts are loaded only on an explicit request. Each save
// must be based on the same bytes last loaded or saved by this editor.
class Store {
  public:
    explicit Store(const EvaContext &context);
    Packet load();
    void save(const Packet &packet);
    void remove();
    void verify() const;

  private:
    std::string project, name, baseline;
};
std::string read_excerpt(const std::string &path);
// Exact saved Workspace evidence, separate from editable local packets.
std::string workspace_preview(const workspace::Context &context);

class Upload {
  public:
    explicit Upload(std::shared_ptr<EvaChannel> channel);
    bool begin(const Packet &packet);
    bool begin_workspace(const workspace::Context &context);
    bool observe(JsonObject *message);
    void cancel();
    bool expire(int64_t now = g_get_monotonic_time());
    bool busy() const { return state != State::Empty; }
    bool ready() const {
        return state == State::Reviewed && channel->active() && deadline > g_get_monotonic_time();
    }
    const std::string &status() const { return notice; }
    // Annotate one outgoing turn, retiring the review even if transmission fails.
    bool authorize(JsonObject *body, const EvaContext &context);

  private:
    enum class State { Empty, Sending, Checking, Reviewed };
    State state = State::Empty;
    std::shared_ptr<EvaChannel> channel;
    std::string packet_id, conversation, payload, digest, receipt, notice;
    size_t sequence = 0, offset = 0, count = 0, bytes = 0;
    int64_t revision = 0, deadline = 0;
    bool start(const std::string &id, int64_t saved_revision, size_t items, size_t text_bytes);
    JsonObject *request(const char *type) const;
    bool transmit(JsonObject *o);
    void clear();
    void fail(const std::string &message);
};
} // namespace temper::materials
