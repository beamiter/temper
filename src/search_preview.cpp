#include "search_preview.hpp"
#include <glib.h>

namespace temper {
namespace {
constexpr size_t max_bytes = 1024 * 1024;
constexpr size_t max_fields = 4096;
constexpr size_t max_line = 64 * 1024;
constexpr size_t max_hits = 10000;

bool escape(gunichar c) {
    return (g_unichar_iscntrl(c) && c != '\n' && c != '\t') || (c >= 0x202a && c <= 0x202e) ||
           (c >= 0x2066 && c <= 0x2069) || c == 0x200e || c == 0x200f || c == 0x061c;
}
} // namespace

SearchPreview::SearchPreview(const std::vector<Block> &blocks) {
    size_t bytes = 0;
    auto push = [&](const Block &b, const std::string &src, bool output) {
        if (src.empty())
            return true;
        if (fields.size() == max_fields || src.size() > max_bytes - bytes)
            return false;
        auto &doc = fields.emplace_back(b.id, output, output && b.output_truncated, std::string{});
        const auto *end = src.data() + src.size();
        for (auto *p = src.data(); p < end;) {
            auto c = g_utf8_get_char_validated(p, end - p);
            if (c == gunichar(-1) || c == gunichar(-2)) {
                doc.text += "�";
                ++p;
            } else {
                auto *next = g_utf8_next_char(p);
                if (escape(c)) {
                    char escaped[24];
                    g_snprintf(escaped, sizeof escaped, "\\u{%x}", c);
                    doc.text += escaped;
                } else
                    doc.text.append(p, next - p);
                p = next;
            }
            if (bytes + doc.text.size() > max_bytes)
                return false;
        }
        bytes += doc.text.size();
        return true;
    };
    for (const auto &b : blocks) {
        if (!push(b, b.command, false) || (b.output_available && !push(b, b.output, true))) {
            oversized = true;
            fields.clear();
            return;
        }
        if (!b.output_available)
            ++missing_outputs;
    }
}

std::string SearchPreview::find(const std::string &query, bool regex, bool exact) {
    results.clear();
    if (oversized)
        return "Preview exceeds 1 MiB or 4096 fields";
    if (fields.empty())
        return "No retained commands or output";
    if (query.empty())
        return "Enter text or /pattern/";
    if (query.size() > 8 * 1024)
        return "Preview query exceeds 8 KiB";
    g_autofree char *escaped = regex ? nullptr : g_regex_escape_string(query.c_str(), -1);
    auto pattern = regex ? "(*LIMIT_MATCH=50000)(*LIMIT_DEPTH=256)" + query : std::string(escaped);
    auto flags = GRegexCompileFlags(exact ? 0 : G_REGEX_CASELESS);
    g_autoptr(GRegex) expression = g_regex_new(pattern.c_str(), flags, G_REGEX_MATCH_DEFAULT, nullptr);
    if (!expression)
        return "Invalid regular expression";
    if (g_regex_match(expression, "", G_REGEX_MATCH_DEFAULT, nullptr))
        return "Empty matches are unsupported";

    // Search each logical line separately and translate monotone byte offsets
    // to scalar offsets in a single pass. A hit never crosses fields or lines.
    auto fail = [&](const char *reason) {
        results.clear();
        return std::string(reason);
    };
    auto deadline = g_get_monotonic_time() + 100000;
    for (size_t index = 0; index < fields.size(); ++index) {
        const auto &doc = fields[index].text;
        size_t position = 0;
        int base = 0;
        while (position < doc.size()) {
            auto end = doc.find('\n', position);
            auto size = (end == std::string::npos ? doc.size() : end) - position;
            if (size > max_line)
                return fail("Preview line exceeds 64 KiB");
            if (g_get_monotonic_time() > deadline)
                return fail("Preview time limit reached");
            auto *line = doc.data() + position;
            g_autoptr(GMatchInfo) match = nullptr;
            g_autoptr(GError) error = nullptr;
            g_regex_match_full(expression, line, size, 0, G_REGEX_MATCH_DEFAULT, &match, &error);
            int previous = 0;
            while (match && g_match_info_matches(match)) {
                int first, last;
                if (!g_match_info_fetch_pos(match, 0, &first, &last) || first < previous || last <= first)
                    return fail("Empty or overlapping matches are unsupported");
                if (results.size() == max_hits)
                    return fail("More than 10000 matches. Narrow the search.");
                if (g_get_monotonic_time() > deadline)
                    return fail("Preview time limit reached");
                int start = base + g_utf8_strlen(line + previous, first - previous);
                base = start + g_utf8_strlen(line + first, last - first);
                results.push_back({index, start, base});
                previous = last;
                if (!g_match_info_next(match, &error))
                    break;
            }
            if (error)
                return fail("Preview regex evaluation limit reached");
            base += g_utf8_strlen(line + previous, size - previous) + 1;
            position += size + 1;
        }
    }
    return results.empty() ? "No matches in retained text" : "";
}
} // namespace temper
