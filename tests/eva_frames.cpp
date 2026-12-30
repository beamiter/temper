#include "eva_frames.hpp"

#include <algorithm>
#include <cassert>
#include <vector>

namespace {
using namespace temper::eva_frames_detail;
using std::int64_t;

auto confirmed = [](int64_t) { return Timing{true, 42}; };
void submit(Queue &q, int64_t n) {
    q.before(n);
    q.painted(n);
    q.after(n);
}

void ordering() {
    Queue q;
    q.expect("host/1", "", 1);
    submit(q, 1);
    q.painted(2);
    q.after(2);
    q.before(2);
    q.after(2);
    q.before(3);
    q.painted(4);
    q.after(3);
    q.before(4);
    q.painted(4);
    q.after(5);
    assert(!q.poll(confirmed));

    // Revocation during a draw cannot turn the current frame into a
    // clearance. A duplicate before-paint must not advance the boundary.
    q.before(6);
    q.painted(6);
    q.expect("", "host/1", 6);
    submit(q, 6);
    assert(!q.poll(confirmed));
    q.before(7);
    submit(q, 7);
    assert(!q.poll([](int64_t n) {
        assert(n == 7);
        return Timing{false, 999};
    }));
    auto result = q.poll(confirmed);
    assert(result && result->cleared && result->key == "host/1" && result->serial == 5);
    assert(!q.waiting() && q.clear_reported());
    submit(q, 8);
    assert(!q.poll(confirmed));

    q.expect("host/2", "", 8);
    submit(q, 9);
    q.expect("replacement/2", "", 9);
    assert(!q.poll(confirmed));
    submit(q, 10);
    q.expect("replacement/2", "", 10);
    auto body = q.poll(confirmed);
    assert(body && !body->cleared && body->key == "replacement/2" && body->serial > result->serial);
    q.expect("bad", "ambiguous", 10);
    submit(q, 11);
    assert(!q.poll(confirmed));
}

void timings() {
    Queue q;
    q.expect("body", "", -1);
    for (int64_t n = 0; n < 100; ++n)
        submit(q, n);
    std::vector<int64_t> pending;
    assert(!q.poll([&](int64_t n) {
        pending.push_back(n);
        return Timing{false, 0};
    }));
    assert(pending.size() == 8 && pending.front() == 0 && pending.back() == 7);
    auto first = q.poll([](int64_t n) -> std::optional<Timing> {
        if (n == 0)
            return {};
        if (n == 1)
            return Timing{true, 0};
        if (n == 2)
            return Timing{true, -1};
        if (n == 3)
            return Timing{false, 1};
        return Timing{true, 1};
    });
    assert(first && first->serial == 5 && first->key == "body");
    assert(!q.poll(confirmed));

    q.expect("", "body", 99);
    submit(q, 100);
    q.reset_domain(); // unmap and remap with the same numeric frame
    q.painted(100);
    q.after(100);
    assert(!q.poll(confirmed));
    submit(q, 100);
    submit(q, 0); // replacement clock or counter reset
    auto clear = q.poll([](int64_t n) {
        assert(n == 0);
        return Timing{true, 2};
    });
    assert(clear && clear->serial == 103 && clear->cleared);

    q.expect("b", "", 0);
    submit(q, 1);
    assert(!q.poll([](int64_t) { return Timing{true, 0}; }));
    assert(!q.poll(confirmed));
    assert(q.waiting());
}

struct Draw {
    temper::EvaFrames *frames;
    std::vector<int64_t> drawn;
    bool report = false;
    static void paint(GtkDrawingArea *area, cairo_t *cr, int, int, void *data) {
        auto *d = static_cast<Draw *>(data);
        cairo_set_source_rgb(cr, .2, .3, .5);
        cairo_paint(cr);
        if (d->report) {
            auto *clock = gtk_widget_get_frame_clock(GTK_WIDGET(area));
            d->drawn.push_back(gdk_frame_clock_get_frame_counter(clock));
            d->frames->painted();
        }
    }
};

void pump() {
    auto end = g_get_monotonic_time() + 80000;
    do {
        g_main_context_iteration(nullptr, false);
        g_usleep(1500);
    } while (g_get_monotonic_time() < end);
}

// Xvfb and some physical backends never return a positive timestamp. Any
// receipt that is observed must have an independent native timing witness.
void native() {
    auto *window = GTK_WINDOW(gtk_window_new());
    auto *host = gtk_drawing_area_new();
    gtk_window_set_child(window, host);
    gtk_window_set_default_size(window, 140, 100);
    temper::EvaFrames frames(host);
    Draw d{&frames, {}};
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(host), Draw::paint, &d, nullptr);
    auto forbidden = [](auto, bool, auto) { assert(false); };
    frames.expect("body", "");
    frames.painted();
    frames.poll(forbidden);
    gtk_window_present(window);
    pump();
    frames.poll(forbidden); // a native frame alone is insufficient
    d.report = true;
    gtk_widget_queue_draw(host);
    pump();
    gtk_widget_set_visible(host, false);
    frames.poll(forbidden); // unmapping invalidates even completed frames
    d.drawn.clear();
    gtk_widget_set_visible(host, true);
    gtk_widget_queue_draw(host);
    pump();
    frames.poll([&](std::string key, bool clear, std::uint64_t serial) {
        assert(key == "body" && !clear && serial);
        auto *clock = gtk_widget_get_frame_clock(host);
        assert(std::ranges::any_of(d.drawn, [clock](int64_t n) {
            auto *t = gdk_frame_clock_get_timings(clock, n);
            return t && gdk_frame_timings_get_complete(t) && gdk_frame_timings_get_presentation_time(t) > 0;
        }));
    });
    frames.expect("", "body");
    frames.poll(forbidden);
    gtk_window_destroy(window);
    frames.painted();
    frames.poll(forbidden);
}
} // namespace

int main() {
    ordering();
    timings();
    if (gtk_init_check())
        native();
}
