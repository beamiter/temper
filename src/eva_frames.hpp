#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <gtk/gtk.h>
#include <memory>
#include <optional>
#include <string>

namespace temper {
// GTK-thread only. The host must draw an empty overlay during retirement,
// even though Eva is no longer visible. A hidden widget cannot prove a clear.
class EvaFrames {
  public:
    explicit EvaFrames(GtkWidget *host);
    ~EvaFrames();
    void expect(std::string shown_key, std::string clearing_key);
    void painted();
    void poll(std::function<void(std::string, bool cleared, std::uint64_t)> proof);

  private:
    struct State;
    std::unique_ptr<State> state;
};

namespace eva_frames_detail {
// The native clock adapter owns these records. Keeping the state machine
// independent of GDK makes each timing and frame-order case testable even
// when the display backend never supplies a presentation timestamp.
struct Timing {
    bool complete;
    std::int64_t presentation_time;
};
struct Proof {
    std::string key;
    bool cleared;
    std::uint64_t serial;
};
class Queue {
  public:
    bool expect(std::string shown, std::string clearing, std::int64_t current);
    void reset_domain(std::int64_t current = -1);
    void before(std::int64_t frame);
    void painted(std::int64_t frame);
    void after(std::int64_t frame);
    std::optional<Proof> poll(const std::function<std::optional<Timing>(std::int64_t)> &lookup);
    bool waiting() const { return !key.empty() && !reported && !exhausted; }
    bool showing() const { return !key.empty() && !cleared; }
    bool clear_reported() const { return cleared && reported; }
    std::int64_t last_frame() const { return last; }

  private:
    struct Stamp {
        std::int64_t frame;
        std::uint64_t serial;
    };
    std::deque<Stamp> pending;
    std::string key;
    std::uint64_t serial = 0;
    std::int64_t last = -1;
    bool cleared = false, reported = false, exhausted = false, open = false, drawn = false;
};
} // namespace eva_frames_detail
} // namespace temper
