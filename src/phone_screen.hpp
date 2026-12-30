#pragma once
#include "history.hpp"
#include <cstdint>
#include <deque>
#include <json-glib/json-glib.h>
#include <set>
#include <vte/vte.h>

namespace temper {
// Trim on completion, before applying visibility. Hiding a card must not
// cause older output to be backfilled into the shared range.
struct PhoneCardTail {
    struct Line {
        std::uint64_t id;
        std::string text;
        bool clipped;
    };
    std::uint64_t after = 0;
    std::deque<Line> lines;
    void append(VteTerminal *vte, const Block &block);
};

// Borrowed only for a synchronous capture. A card pane never falls back to
// scrollback, even when it has no completed commands for this connection.
struct PhoneHistory {
    bool enabled = false;
    const PhoneCardTail *cards = nullptr;
    const std::set<std::uint64_t> *visible = nullptr;
};
// GTK thread only. Caller must check user opt-in and phone_screen_safe()
// first: VTE text exports do not distinguish SGR 8 concealed characters.
// Returns an owned Frame object. No PTY, clipboard or disk history reads.
JsonObject *phone_frame(VteTerminal *vte, std::uint32_t generation, bool writable, PhoneHistory history = {});
} // namespace temper
