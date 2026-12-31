#include "terminal_reference.hpp"
#include "history.hpp"
#include <algorithm>
#include <charconv>
#include <glib.h>

namespace temper {
namespace {
using namespace std;

// Use the upstream terminal source hints. In Quick Select, host:port
// ambiguity is resolved differently, so leave its classifier untouched.
bool source_name(string_view name) {
    bool alnum = false;
    auto dot = name.rfind('.');
    for (auto p = name.data(); p < name.data() + name.size(); p = g_utf8_next_char(p)) {
        if (g_unichar_isalnum(g_utf8_get_char(p)))
            alnum |= p < name.data() + min(name.size(), dot);
        else if (*p != '.' && *p != '-' && *p != '_')
            return false;
    }
    for (auto exact :
         {"README", "LICENSE", "Makefile", "Dockerfile", "Cargo.lock", ".gitignore", ".editorconfig"})
        if (name == exact)
            return true;
    if (!alnum || dot == string_view::npos)
        return false;
    constexpr string_view allowed =
        " png jpg jpeg md mdx txt json jsonc toml yaml yml rs ts tsx js jsx mjs cjs html css scss svg xml "
        "py sh c h cpp hpp go java ";
    string ext = " ";
    for (auto c : name.substr(dot + 1))
        ext += g_ascii_tolower(c);
    return allowed.find(ext + ' ') != string_view::npos;
}

bool positive(string_view s, int &value) {
    auto r = from_chars(s.data(), s.data() + s.size(), value);
    return r.ec == errc{} && r.ptr == s.data() + s.size() && value > 0;
}

bool position(string_view suffix, TerminalReference &ref) {
    if (suffix.starts_with(", line "))
        return positive(suffix.substr(7), ref.line);
    bool anchor = suffix.starts_with("#L") || suffix.starts_with("#l");
    if (!anchor && !suffix.starts_with(':'))
        return false;
    suffix.remove_prefix(anchor ? 2 : 1);
    auto at = suffix.find_first_of(":-");
    if (!positive(suffix.substr(0, at), ref.line))
        return false;
    if (at == string_view::npos)
        return true;
    if (suffix[at] == ':')
        return !anchor && positive(suffix.substr(at + 1), ref.column);
    auto last = suffix.substr(at + 1);
    if (anchor && (last.starts_with('L') || last.starts_with('l')))
        last.remove_prefix(1);
    return positive(last, ref.last) && ref.last >= ref.line;
}
} // namespace

optional<TerminalReference> terminal_reference(string_view hit) {
    if (hit.size() > 4096 || !safe_history_text(hit))
        return nullopt;
    TerminalReference ref;
    string_view suffix;
    bool quoted = false;
    for (string_view pair : {"\"\"", "''", "``", "“”", "「」"}) {
        auto n = pair.size() / 2;
        if (!hit.starts_with(pair.substr(0, n)))
            continue;
        auto end = hit.find(pair.substr(n), n);
        if (end == string_view::npos)
            return nullopt;
        quoted = true;
        suffix = hit.substr(end + n);
        ref.outside_quotes = !suffix.empty();
        hit = hit.substr(n, end - n);
        break;
    }
    if (auto pos = hit.find_first_of(":#"); pos != string_view::npos && suffix.empty()) {
        suffix = hit.substr(pos);
        hit = hit.substr(0, pos);
    }
    if (!quoted && suffix.ends_with(':') && suffix.size() > 1)
        suffix.remove_suffix(1); // compiler diagnostic ending in :line:column:
    if (!suffix.empty() && !position(suffix, ref))
        return nullopt;
    if (hit.empty() || hit.starts_with('-') || hit.starts_with(' ') || hit.ends_with(' ') ||
        hit.ends_with('/') || hit.starts_with("//") || hit.find_first_of("$<>|?#:\\") != string_view::npos ||
        (hit.starts_with('~') && !hit.starts_with("~/")) || (!quoted && hit.find(' ') != string_view::npos))
        return nullopt;
    if (hit.find('/') == string_view::npos && !source_name(hit) &&
        !(quoted && hit.find('.') != string_view::npos && hit.find(' ') != string_view::npos))
        return nullopt;
    ref.path = hit;
    ref.suffix = suffix;
    return ref;
}
} // namespace temper
