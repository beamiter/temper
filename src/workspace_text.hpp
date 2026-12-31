#pragma once
#include <glib.h>
#include <string>

namespace temper::workspace {
inline bool plain_character(gunichar c, bool multiline) {
    if (multiline && (c == '\n' || c == '\t'))
        return true;
    return !(g_unichar_iscntrl(c) || g_unichar_type(c) == G_UNICODE_FORMAT || c == 0x2028 || c == 0x2029 ||
             c == 0xfffd || c == 0x034f || c == 0x2800 || c == 0x3164 || c == 0xffa0 ||
             (c >= 0x115f && c <= 0x1160) || (c >= 0x17b4 && c <= 0x17b5) || (c >= 0x180b && c <= 0x180f) ||
             (c >= 0xfe00 && c <= 0xfe0f) || (c >= 0xfff0 && c <= 0xfff8) || (c >= 0xe0000 && c <= 0xe0fff));
}
// Reject ambiguous text instead of changing bytes between review and upload.
inline bool plain(const std::string &s, bool multiline) {
    if (!g_utf8_validate(s.data(), s.size(), nullptr))
        return false;
    for (auto *p = s.c_str(); *p; p = g_utf8_next_char(p)) {
        if (!plain_character(g_utf8_get_char(p), multiline))
            return false;
    }
    return true;
}
} // namespace temper::workspace
