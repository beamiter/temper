#pragma once
#include <cstdint>
#include <functional>
#include <json-glib/json-glib.h>
#include <memory>

namespace temper {
// Local JWM v1 client for Temper. Instantiate only for an opted-in, non-safe
// session. The GTK thread calls tick() and owns the dispatch callback.
class PhoneLink {
  public:
    // The request is borrowed during dispatch. Return a newly owned response
    // or nullptr to retire the stream. Never dispatch the same operation twice.
    using Dispatch = std::function<JsonObject *(JsonObject *)>;
    explicit PhoneLink(Dispatch dispatch);
    ~PhoneLink();
    void tick();
    // Zero when disconnected. A fresh ID invalidates old view generations.
    std::uint64_t connection() const;
    // Also catches a successful connect and immediate close in one tick.
    bool ended() const;

  private:
    struct State;
    std::unique_ptr<State> state;
};
} // namespace temper
