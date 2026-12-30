#pragma once
#include "file_access.hpp"
#include <algorithm>
#include <git2.h>
#include <stdexcept>
#include <string_view>

namespace temper::git_text {
// The caller has validated the bytes as UTF-8. Escape non-printing characters
// instead of letting terminal escapes or bidi marks affect the review.
inline std::string visible(std::string_view line) {
    using namespace std;
    string text;
    for (auto *p = line.data(); p < line.data() + line.size(); p = g_utf8_next_char(p)) {
        auto c = g_utf8_get_char(p);
        if (local::unsafe(c) || g_unichar_iszerowidth(c)) {
            char escaped[16]{};
            g_snprintf(escaped, sizeof escaped, "\\u{%04X}", unsigned(c));
            text += escaped;
        } else
            text.append(p, g_utf8_next_char(p) - p);
    }
    return text;
}

inline bool binary(const std::string &text) {
    return !g_utf8_validate(text.data(), text.size(), nullptr) ||
           git_blob_data_is_binary(text.data(), text.size());
}

// Diff raw bytes, without consulting repository filters or diff drivers.
// The sink applies the aggregate line, byte and time limits for its view.
inline bool render(const std::string &old, const std::string &next, auto append, std::size_t &added,
                   std::size_t &removed) {
    using namespace std;
    for (auto text : {&old, &next}) {
        if (binary(*text)) {
            append("[Binary or non-UTF-8 content omitted]");
            return false;
        }
        if (count(text->begin(), text->end(), '\n') > 65536)
            throw runtime_error("Patch truncated at the per-file line limit.");
    }
    if (old == next)
        return true;
    git_patch *raw = nullptr;
    if (git_patch_from_buffers(&raw, old.data(), old.size(), nullptr, next.data(), next.size(), nullptr,
                               nullptr) ||
        !raw)
        throw runtime_error("Cannot compute a text patch.");
    unique_ptr<git_patch, decltype(&git_patch_free)> owner(raw, git_patch_free);
    for (size_t i = 0; i < git_patch_num_hunks(raw); ++i) {
        const git_diff_hunk *h = nullptr;
        size_t count = 0;
        if (git_patch_get_hunk(&h, &count, raw, i))
            throw runtime_error("Cannot read a patch hunk.");
        append("@@ -" + to_string(h->old_start) + "," + to_string(h->old_lines) + " +" +
               to_string(h->new_start) + "," + to_string(h->new_lines) + " @@");
        for (size_t n = 0; n < count; ++n) {
            const git_diff_line *line = nullptr;
            if (git_patch_get_line_in_hunk(&line, raw, i, n))
                throw runtime_error("Cannot read a patch line.");
            char sign = line->origin;
            if (sign != '+' && sign != '-' && sign != ' ') {
                append("\\ No newline at end of file");
                continue;
            }
            if (line->content_len > 8192)
                throw runtime_error("Patch truncated at a long line.");
            string_view text(line->content, line->content_len);
            if (text.ends_with('\n'))
                text.remove_suffix(1);
            append(string(1, sign) + visible(text));
            added += sign == '+';
            removed += sign == '-';
        }
    }
    return true;
}
} // namespace temper::git_text
