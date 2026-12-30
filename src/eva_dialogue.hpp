#pragma once
#include "eva_channel.hpp"
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>

namespace temper {
namespace materials {
class Upload;
struct Packet;
} // namespace materials
void eva_dialogue(GtkWindow *parent, std::shared_ptr<EvaChannel> channel, std::string draft = {});
// Import only into a new editor. Nothing is saved or attached to a question.
bool eva_dialogue_materials(GtkWindow *parent, std::shared_ptr<EvaChannel> channel,
                            const materials::Packet &draft);

namespace eva_dialogue_detail {
std::optional<std::string> history_entry_text(JsonObject *entry, const EvaContext &ctx,
                                              const std::string &scope);
// Independent of the widget tree so that tests can supply a private in-memory
// message sink. The sink takes ownership even when it rejects a request.
class Dialogue {
  public:
    Dialogue(EvaContext context, std::function<bool(JsonObject *)> send);
    bool start(const std::string &text, materials::Upload *upload = nullptr);
    void cancel();
    void clear_card();
    const std::string &current_turn() const { return turn; }
    void displayed();
    void clear_history();
    void load(const std::string &scope, bool older);
    enum class Change { None, Turn, Page, Withdrawn };
    Change observe(JsonObject *message);
    bool waiting() const { return !turn.empty(); }
    bool loading() const { return pending != 0; }
    bool older() const { return !loading() && !next.empty() && cursors.size() < 32; }
    std::string status, reply, history, history_status;

  private:
    const EvaContext context;
    std::function<bool(JsonObject *)> send;
    std::string turn, receipt, scope, next;
    std::set<std::string> cursors;
    std::uint64_t pending{};
    bool page(JsonObject *message);
};
} // namespace eva_dialogue_detail
} // namespace temper
