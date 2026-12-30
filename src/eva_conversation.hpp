#pragma once
#include "eva_channel.hpp"

namespace temper {
// Drain replies to closed windows. The v1 control and transfer messages have
// no request ID, so a new dialog must not interpret an old success as its own.
void eva_conversation_observe(const std::shared_ptr<EvaChannel> &channel, JsonObject *message);

namespace eva_dialogue_detail {
enum class Operation { None, Pause, Resume, Clear, Export, Import, Revoke, ImportStatus, ExportThenRevoke };
class Conversation {
  public:
    explicit Conversation(std::shared_ptr<EvaChannel> channel);
    Conversation(const Conversation &) = delete;
    Conversation &operator=(const Conversation &) = delete;
    void open();
    void close();
    void pause();
    void resume();
    void reset();
    void offer();
    void claim(const std::string &code);
    void revoke();
    bool observe(JsonObject *message, const std::string &current_turn = {});
    bool tick();
    bool paused() const { return paused_; }
    unsigned generation() const { return generation_; }
    bool ready() const;
    bool busy() const;
    const std::string &code() const { return code_; }
    const std::string &status() const { return status_; }
    const std::string &sources() const { return sources_; }
    unsigned count() const { return count_; }
    void forget_sources();
    static bool valid_code(const std::string &value);
    // This read-only scope becomes available after an acknowledged import.
    // Neither opening the page nor receiving the transfer fetches any text.
    GtkWidget *history_widget();
    bool history_available() const;
    bool load_history(bool older = false);
    bool history_loading() const;
    bool history_older() const;
    const std::string &history_text() const;
    const std::string &history_status() const;

  private:
    struct History;
    std::shared_ptr<EvaChannel> channel;
    std::shared_ptr<History> history;
    Operation pending = Operation::None, retired = Operation::None;
    std::string id, status_, code_, sources_, source_turn;
    unsigned count_ = 0, generation_ = 0;
    int64_t expires = 0;
    bool paused_ = true, opened = false, withdrawn = false;
    bool send(Operation op, const std::string &code = {});
    void forget();
    void read_sources(JsonObject *message, const std::string &turn);
    void receive_control(JsonObject *message);
    void receive_transfer(JsonObject *message);
};
} // namespace eva_dialogue_detail
} // namespace temper
