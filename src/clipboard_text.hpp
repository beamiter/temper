#pragma once
#include <functional>
#include <gdk/gdk.h>
#include <optional>
#include <string>

namespace temper {
// On the calling main context, deliver UTF-8 plain text up to 1 MiB once.
// Cancellation, unavailable data or invalid text delivers std::nullopt.
void read_clipboard_text(GdkClipboard *clipboard, GCancellable *cancel,
                         std::function<void(std::optional<std::string>)> done);
} // namespace temper
