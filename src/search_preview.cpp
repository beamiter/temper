#include "search_preview.hpp"
#include <glib.h>

namespace temper {
namespace {
constexpr size_t max_bytes = 1024 * 1024;
constexpr size_t max_fields = 4096;
constexpr size_t max_line = 64 * 1024;
constexpr size_t max_hits = 10000;
constexpr int max_copy_lines = 500;
constexpr std::string_view marker = "[... truncated ...]\n";

bool escape(gunichar c) {
    return (g_unichar_iscntrl(c) && c != '\n' && c != '\t') || (c >= 0x202a && c <= 0x202e) ||
           (c >= 0x2066 && c <= 0x2069) || c == 0x200e || c == 0x200f || c == 0x061c;
}
bool incomplete(const SearchPreview::Document &doc, size_t first, size_t last) {
    if (!doc.output)
        return doc.text == "[command too long to report]" || doc.text == "(command capture unavailable)";
    if (!doc.truncated)
        return false;
    // Terminal::finish retains a suffix after the marker, possibly starting
    // inside a line. With unknown truncation provenance distrust both edges.
    return first == 0 || (doc.text.starts_with(marker) ? first == marker.size() : last == doc.text.size());
}
SearchPreview::Excerpt reject(const char *reason) {
    return {{}, reason};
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
        doc.private_record = b.private_record;
        const auto *end = src.data() + src.size();
        size_t line = 0;
        for (auto *p = src.data(); p < end;) {
            if (*p == '\r' && p + 1 < end && p[1] == '\n') {
                ++p;
                continue;
            }
            auto c = g_utf8_get_char_validated(p, end - p);
            bool invalid = c == gunichar(-1) || c == gunichar(-2);
            // A displayed escape or replacement is not the original line.
            if (invalid || escape(c) || c == 0xfffd || c == 0x034f || c == 0x2028 || c == 0x2029 ||
                g_unichar_type(c) == G_UNICODE_FORMAT) {
                doc.unsafe_lines.resize(line + 1);
                doc.unsafe_lines[line] = true;
            }
            if (invalid) {
                doc.text += "�";
                ++p;
            } else {
                if (c == '\n')
                    ++line;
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
    if (!g_utf8_validate(query.data(), query.size(), nullptr))
        return "Invalid search text";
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
        size_t position = 0, line_number = 0;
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
            g_regex_match_full(expression, line, size, 0, G_REGEX_MATCH_NOTEMPTY, &match, &error);
            int previous = 0;
            while (match && g_match_info_matches(match)) {
                int first, last;
                if (!g_match_info_fetch_pos(match, 0, &first, &last) || first < previous || last <= first)
                    return fail("Empty or overlapping matches are unsupported");
                if (size_t(last) > size || (line[first] & 0xc0) == 0x80 ||
                    (size_t(last) < size && (line[last] & 0xc0) == 0x80))
                    return fail("Match splits a UTF-8 character");
                if (results.size() == max_hits)
                    return fail("More than 10000 matches. Narrow the search.");
                if (g_get_monotonic_time() > deadline)
                    return fail("Preview time limit reached");
                int start = base + g_utf8_strlen(line + previous, first - previous);
                base = start + g_utf8_strlen(line + first, last - first);
                results.push_back({index, start, base, line_number, position, position + size});
                previous = last;
                if (!g_match_info_next(match, &error))
                    break;
            }
            if (error)
                return fail("Preview regex evaluation limit reached");
            base += g_utf8_strlen(line + previous, size - previous) + 1;
            position += size + 1;
            ++line_number;
        }
    }
    return results.empty() ? "No matches in retained text" : "";
}

SearchPreview::Excerpt SearchPreview::extract(size_t current, Slice slice) const {
    if (current >= results.size())
        return reject("No matching line");
    Excerpt result;
    auto unsafe = [](const Document &doc, size_t line) {
        return line < doc.unsafe_lines.size() && doc.unsafe_lines[line];
    };
    if (slice == Slice::matches) {
        // Hits are ordered by field then position. Repeated text in another
        // line or field is a distinct result, even when it looks identical.
        const Hit *previous = nullptr;
        for (auto &hit : results) {
            if (previous && previous->document == hit.document && previous->line == hit.line)
                continue;
            auto &doc = fields[hit.document];
            if (doc.private_record)
                return reject("Matches include a private record. Nothing copied.");
            if (incomplete(doc, hit.first, hit.last) || unsafe(doc, hit.line))
                return reject("A matching line is incomplete or unsafe. Nothing copied.");
            if (result.lines == max_copy_lines ||
                result.text.size() + (previous ? 1 : 0) + hit.last - hit.first > max_line)
                return reject("More than 500 lines or 64 KiB. Narrow your search.");
            if (previous)
                result.text += '\n';
            result.text.append(doc.text, hit.first, hit.last - hit.first);
            ++result.lines;
            previous = &hit;
        }
        return result;
    }

    auto &hit = results[current];
    auto &doc = fields[hit.document];
    if (incomplete(doc, hit.first, hit.last) || unsafe(doc, hit.line))
        return reject("This line may be incomplete or contain unsafe characters.");
    size_t first = hit.first, last = hit.last;
    result.lines = 1;
    if (slice == Slice::context) {
        for (int i = 0; i < 2 && first; ++i) {
            auto prev = first > 1 ? doc.text.rfind('\n', first - 2) : std::string::npos;
            auto begin = prev == std::string::npos ? 0 : prev + 1;
            if (incomplete(doc, begin, first - 1)) {
                result.omitted = true;
                break;
            }
            first = begin;
            ++result.before;
            ++result.lines;
        }
        for (int i = 0; i < 2 && last + 1 < doc.text.size(); ++i) {
            auto next = doc.text.find('\n', last + 1);
            auto end = next == std::string::npos ? doc.text.size() : next;
            if (incomplete(doc, last + 1, end)) {
                result.omitted = true;
                break;
            }
            last = end;
            ++result.lines;
        }
        if (last - first > max_line)
            return reject("Context exceeds 64 KiB. Try Copy match.");
        for (int i = 0; i < result.lines; ++i)
            if (unsafe(doc, hit.line - result.before + i))
                return reject("Unsafe context. Try Copy match.");
    }
    result.text = doc.text.substr(first, last - first);
    return result;
}
} // namespace temper
