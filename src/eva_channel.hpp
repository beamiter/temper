#pragma once

#include <cstdint>
#include <functional>
#include <gtk/gtk.h>
#include <json-glib/json-glib.h>
#include <memory>
#include <string>
#include <vector>

namespace temper {

struct EvaContext {
    std::string host_id, pane_id, project_id;
    uint64_t revision = 0;
    std::string task_id = {};
    JsonObject *encode() const;
    bool matches(JsonObject *message) const;
};

class EvaChannel {
  public:
    // transmit and receive borrow the JSON object for the duration of the call.
    EvaChannel(EvaContext context, std::function<bool(JsonObject *)> transmit, bool extended = true);
    ~EvaChannel();
    EvaChannel(const EvaChannel &) = delete;
    EvaChannel &operator=(const EvaChannel &) = delete;
    const EvaContext &context() const { return context_; }
    bool send(JsonObject *body); // takes ownership even when disconnected
    void listen(GtkWindow *dialog, std::function<void(JsonObject *)> on_message);
    void receive(JsonObject *message);
    void invalidate();
    bool extended() const { return extended_; }
    bool active() const { return bool(transmit_); }

  private:
    struct Slot;
    const EvaContext context_;
    const bool extended_;
    std::function<bool(JsonObject *)> transmit_;
    std::vector<std::weak_ptr<Slot>> listeners_;
};
} // namespace temper
