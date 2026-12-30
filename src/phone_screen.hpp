#pragma once
#include <cstdint>
#include <json-glib/json-glib.h>
#include <vte/vte.h>

namespace temper {
// GTK thread only. Caller must check user opt-in and phone_screen_safe()
// first: VTE text exports do not distinguish SGR 8 concealed characters.
// Returns an owned Frame object. No PTY, clipboard or scrollback reads.
JsonObject *phone_frame(VteTerminal *vte, std::uint32_t generation, bool writable);
} // namespace temper
