#pragma once

#include <cstddef>
#include <vte/vte.h>

namespace temper {
// The shell owns the process PTY. A raw front PTY lets VTE continue to
// handle IME, mouse protocols, paste, key bindings and terminal responses.
bool attach_media(VteTerminal *terminal, GtkOverlay *overlay);
void detach_media(VteTerminal *terminal);
VtePty *media_pty(VteTerminal *terminal);
void start_media(VteTerminal *terminal, GPid shell);
bool phone_screen_safe(VteTerminal *term);
size_t media_images(VteTerminal *terminal);
} // namespace temper
