// Adapted from Forge's GTK presentation evidence rules (MIT OR Apache-2.0).
#include "eva_frames.hpp"
#include <algorithm>
#include <limits>
#include <utility>

namespace temper {
namespace eva_frames_detail {
bool Queue::expect(std::string shown, std::string clearing, std::int64_t current) {
    if (!shown.empty() && !clearing.empty()) {
        shown.clear();
        clearing.clear();
    }
    const bool clear = !clearing.empty();
    const auto &next = clear ? clearing : shown;
    if (key == next && cleared == clear)
        return false;
    key = clear ? std::move(clearing) : std::move(shown);
    cleared = clear;
    reported = false;
    // Also exclude a before-paint signal already in progress whose handler
    // has not run yet. That frame began before this transition.
    reset_domain(current);
    return true;
}

void Queue::reset_domain(std::int64_t current) {
    pending.clear();
    last = current;
    open = drawn = false;
}

void Queue::before(std::int64_t frame) {
    if (frame < 0 || exhausted) {
        reset_domain();
        return;
    }
    if (last == frame)
        return;
    if (frame < last)
        reset_domain();
    if (serial == std::numeric_limits<std::uint64_t>::max()) {
        exhausted = true;
        reset_domain();
        return;
    }
    ++serial;
    last = frame;
    open = waiting();
    drawn = false;
}

void Queue::painted(std::int64_t frame) {
    if (open && frame == last)
        drawn = true;
}

void Queue::after(std::int64_t frame) {
    // Keep the oldest outstanding candidates. A fast animation must not
    // replace a slow compositor's evidence with each successive draw.
    if (open && drawn && frame == last && pending.size() < 8)
        pending.push_back({frame, serial});
    open = drawn = false;
}

std::optional<Proof> Queue::poll(const std::function<std::optional<Timing>(std::int64_t)> &lookup) {
    for (auto it = pending.begin(); it != pending.end();) {
        auto timing = lookup(it->frame);
        if (!timing || timing->complete) {
            if (timing && timing->presentation_time > 0) {
                auto receipt = Proof{key, cleared, it->serial};
                reported = true;
                reset_domain(last);
                return receipt;
            }
            it = pending.erase(it);
        } else
            ++it;
    }
    return {};
}
} // namespace eva_frames_detail

struct EvaFrames::State {
    GtkWidget *host;
    GdkFrameClock *clock{};
    GdkSurface *surface{}, *origin{};
    eva_frames_detail::Queue queue;
    gint64 next_probe{}, delay{};
    bool clear_proven = false;

    explicit State(GtkWidget *w) : host(w) {
        if (!host)
            return;
        g_object_add_weak_pointer(G_OBJECT(host), reinterpret_cast<gpointer *>(&host));
        g_signal_connect(host, "map", G_CALLBACK(+[](GtkWidget *, State *s) { s->refresh(); }), this);
        g_signal_connect(host, "unmap", G_CALLBACK(+[](GtkWidget *, State *s) { s->detach(); }), this);
        refresh();
    }

    ~State() {
        if (host) {
            g_signal_handlers_disconnect_by_data(host, this);
            g_object_remove_weak_pointer(G_OBJECT(host), reinterpret_cast<gpointer *>(&host));
        }
        detach();
        g_clear_object(&origin);
    }

    void detach() {
        queue.reset_domain();
        if (clock) {
            g_signal_handlers_disconnect_by_data(clock, this);
            g_clear_object(&clock);
        }
        g_clear_object(&surface);
    }

    GdkSurface *native_surface() const {
        if (!host || !gtk_widget_get_mapped(host))
            return nullptr;
        auto *native = gtk_widget_get_native(host);
        auto *s = native ? gtk_native_get_surface(native) : nullptr;
        return s && !gdk_surface_is_destroyed(s) ? s : nullptr;
    }

    bool current() const {
        return surface && clock && native_surface() == surface && gdk_surface_get_mapped(surface) &&
               gtk_widget_get_frame_clock(host) == clock && gdk_surface_get_frame_clock(surface) == clock;
    }

    void reset_probe() {
        delay = 100000;
        next_probe = g_get_monotonic_time() + delay;
    }

    void refresh() {
        auto *s = native_surface();
        auto *c = s ? gtk_widget_get_frame_clock(host) : nullptr;
        if (c == clock && s == surface)
            return;
        detach();
        if (!s || !c || gdk_surface_get_frame_clock(s) != c)
            return;
        // A queue belongs to exactly this pair of strongly held objects.
        // Never look up an old frame number on a new clock or surface.
        surface = GDK_SURFACE(g_object_ref(s));
        clock = GDK_FRAME_CLOCK(g_object_ref(c));
        queue.reset_domain(gdk_frame_clock_get_frame_counter(clock));
        reset_probe();
        g_signal_connect(clock, "before-paint", G_CALLBACK(+[](GdkFrameClock *c, State *s) {
                             if (c == s->clock && s->current())
                                 s->queue.before(gdk_frame_clock_get_frame_counter(c));
                             else
                                 s->queue.reset_domain();
                         }),
                         this);
        g_signal_connect_after(clock, "after-paint", G_CALLBACK(+[](GdkFrameClock *c, State *s) {
                                   if (c == s->clock && s->current())
                                       s->queue.after(gdk_frame_clock_get_frame_counter(c));
                                   else
                                       s->queue.reset_domain();
                               }),
                               this);
    }
};

EvaFrames::EvaFrames(GtkWidget *host) : state(std::make_unique<State>(host)) {
}
EvaFrames::~EvaFrames() = default;

void EvaFrames::expect(std::string shown, std::string clearing) {
    auto &s = *state;
    s.refresh();
    auto frame = s.clock ? gdk_frame_clock_get_frame_counter(s.clock) : -1;
    if (s.queue.expect(std::move(shown), std::move(clearing), frame)) {
        // An empty state may just mean a receipt is in flight. Retain
        // the old surface until a fresh grant follows a proven clearance.
        if (s.clear_proven && s.queue.showing()) {
            g_clear_object(&s.origin);
            s.clear_proven = false;
        }
        s.reset_probe();
    }
}

void EvaFrames::painted() {
    auto &s = *state;
    if (!s.current())
        return;
    if (s.queue.showing() && !s.origin)
        s.origin = GDK_SURFACE(g_object_ref(s.surface));
    if (!s.origin || s.surface == s.origin)
        s.queue.painted(gdk_frame_clock_get_frame_counter(s.clock));
}

void EvaFrames::poll(std::function<void(std::string, bool, std::uint64_t)> proof) {
    auto &s = *state;
    s.refresh();
    if (!s.current() || (s.origin && s.surface != s.origin)) {
        s.queue.reset_domain();
        return;
    }
    if (!proof || !s.queue.waiting())
        return;
    auto frame = gdk_frame_clock_get_frame_counter(s.clock);
    if (frame < s.queue.last_frame())
        s.queue.reset_domain(frame);
    auto result = s.queue.poll([&](std::int64_t n) -> std::optional<eva_frames_detail::Timing> {
        if (n < gdk_frame_clock_get_history_start(s.clock) || n > frame)
            return {};
        auto *timings = gdk_frame_clock_get_timings(s.clock, n);
        if (!timings || gdk_frame_timings_get_frame_counter(timings) != n)
            return {};
        if (!gdk_frame_timings_get_complete(timings))
            return eva_frames_detail::Timing{false, 0};
        return eva_frames_detail::Timing{true, gdk_frame_timings_get_presentation_time(timings)};
    });
    if (result) {
        s.clear_proven = result->cleared;
        // The callback may change state or destroy the window.
        proof(std::move(result->key), result->cleared, result->serial);
        return;
    }
    // Deadlines only request another draw. No amount of elapsed time,
    // including a complete timing with an unknown timestamp, proves a frame.
    auto now = g_get_monotonic_time();
    if (now >= s.next_probe) {
        s.delay = std::min<gint64>(1000000, 2 * s.delay);
        s.next_probe = now + s.delay;
        gtk_widget_queue_draw(s.host);
    }
}
} // namespace temper
