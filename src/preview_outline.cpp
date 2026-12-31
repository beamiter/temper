#include "preview_outline.hpp"
#include "file_access.hpp"
#include <algorithm>
#include <initializer_list>

namespace temper::local {
std::string_view preview_language_hint(std::string_view path) {
    auto name = path.substr(path.rfind('/') + 1);
    // A literal filename may itself end in :line:column. Never change the
    // filename being read or copied when guessing the language.
    for (int i = 0; i < 2; ++i) {
        auto pos = name.rfind(':');
        if (pos == name.npos || pos + 1 == name.size() ||
            name.find_first_not_of("0123456789", pos + 1) != name.npos)
            break;
        name = name.substr(0, pos);
    }
    return name;
}

// Keep expensive syntax work away from large files and minified lines.
bool preview_can_highlight(std::string_view text) {
    if (text.empty() || text.size() > 256 * 1024)
        return false;
    while (!text.empty()) {
        auto length = std::min(text.size(), text.find('\n'));
        if (length > 4096)
            return false;
        text.remove_prefix(std::min(text.size(), length + 1));
    }
    return true;
}

namespace {
using namespace std;
using Text = string_view;
enum class Language { Plain, Markdown, Python, Rust, Go, Script, CFamily, Other, Proto, Toml, Yaml };

bool one_of(Text value, initializer_list<Text> choices) {
    return ranges::find(choices, value) != choices.end();
}

Language language(Text path) {
    using enum Language;
    auto name = preview_language_hint(path);
    auto pos = name.rfind('.');
    if (!pos || pos == Text::npos)
        return Plain;
    string ext(name.substr(pos + 1));
    for (auto &ch : ext)
        ch = g_ascii_tolower(ch);
    if (one_of(ext, {"md", "markdown", "mdx"}))
        return Markdown;
    if (one_of(ext, {"py", "pyi"}))
        return Python;
    if (ext == "rs")
        return Rust;
    if (ext == "go")
        return Go;
    if (one_of(ext, {"js", "jsx", "cjs", "mjs", "ts", "tsx", "cts", "mts"}))
        return Script;
    if (one_of(ext, {"c", "h", "cc", "cpp", "cxx", "hh", "hpp", "hxx", "java"}))
        return CFamily;
    if (one_of(ext, {"kt", "kts", "swift", "rb", "zig"}))
        return Other;
    if (one_of(ext, {"toml", "ini", "conf", "cfg"}))
        return Toml;
    if (one_of(ext, {"yaml", "yml"}))
        return Yaml;
    return ext == "proto" ? Proto : Plain;
}

Text trim(Text s) {
    auto start = s.find_first_not_of(" \t\r");
    return start == Text::npos ? Text{} : s.substr(start, s.find_last_not_of(" \t\r") - start + 1);
}

struct Fence {
    char marker{};
    size_t width{};
    Text heading(Text line, int &level) {
        size_t indent = line.find_first_not_of(' ');
        if (indent > 3 || line[indent] == '\t')
            return {};
        line = trim(line);
        if (line.empty())
            return {};
        auto ch = line.front();
        auto n = min(line.size(), line.find_first_not_of(ch));
        if ((ch == '`' || ch == '~') && n >= 3) {
            if (!marker && (ch != '`' || line.find('`', n) == Text::npos))
                *this = {ch, n};
            else if (ch == marker && n >= width && n == line.size())
                *this = {};
            return {};
        }
        if (marker || ch != '#' || n > 6 || n == line.size() || (line[n] != ' ' && line[n] != '\t'))
            return {};
        auto title = trim(line.substr(n));
        auto end = title.find_last_not_of('#');
        if (end != Text::npos && (title[end] == ' ' || title[end] == '\t'))
            title = trim(title.substr(0, end));
        level = int(n);
        return title;
    }
};

Text identifier(Text s) {
    size_t n = 0;
    while (n < s.size()) {
        auto *p = s.data() + n;
        auto c = g_utf8_get_char(p);
        if (!g_unichar_isalnum(c) && !g_unichar_ismark(c) && c != '_' && c != '$')
            break;
        n += g_utf8_next_char(p) - p;
    }
    return s.substr(0, n);
}

// Heuristic only. Restrict ordinary C/C++ and Java function guesses to a
// typed, single-line signature with an opening brace, excluding call sites.
string function_name(Text line) {
    auto open = line.find('('), brace = line.find('{');
    if (brace == Text::npos || open >= brace || line.find(')', open) >= brace ||
        line.find_first_of(";=}") < open)
        return {};
    auto head = trim(line.substr(0, open));
    auto split = head.find_last_of(" \t*&");
    if (split == Text::npos || !split || head.starts_with("if ") || head.starts_with("return ") ||
        head.starts_with("else ") || head.front() == '#' || head.front() == '/')
        return {};
    auto name = head.substr(split + 1);
    auto method = name.substr(name.rfind(':') + 1);
    if (method.empty() || identifier(method) != method || one_of(method, {"if", "while", "for", "switch"}))
        return {};
    return string(name) + "()";
}

string symbol(Language lang, Text line, int &level) {
    using enum Language;
    if (lang == Toml) {
        level = line.starts_with("[[") ? 2 : 1;
        return line.size() > 2 && line.starts_with('[') && line.ends_with(']') ? string(line) : "";
    }
    if (lang == Yaml) {
        auto colon = line.find(':');
        auto key = line.substr(0, colon);
        if (level != 1 || colon == Text::npos || key.empty() || key.front() == '-' ||
            !ranges::all_of(key,
                            [](char c) { return g_ascii_isalnum(c) || c == '_' || c == '-' || c == '.'; }))
            return {};
        return string(key);
    }
    if (lang == Go && level != 1)
        return {};
    if (lang == Rust && line.starts_with("pub(")) {
        auto end = line.find(')');
        if (end == Text::npos)
            return {};
        line = trim(line.substr(end + 1));
    }
    while (!line.empty()) {
        auto word = line.substr(0, line.find_first_of(" \t"));
        if (lang == Rust && word.starts_with("impl<"))
            word = "impl";
        auto rest = trim(line.substr(word.size()));
        bool found = false;
        switch (lang) {
        case Python:
            found = one_of(word, {"class", "def"});
            break;
        case Rust:
            found = one_of(word, {"fn", "struct", "enum", "trait", "impl", "mod", "type"});
            if (word == "impl" && rest.starts_with('<')) {
                auto end = rest.find('>');
                if (end == Text::npos)
                    return {};
                rest = trim(rest.substr(end + 1));
            }
            break;
        case Script:
            found = one_of(word, {"function", "class", "interface", "type", "enum"});
            break;
        case Go:
            found = one_of(word, {"func", "type"});
            if (word == "func" && rest.starts_with('(')) {
                auto end = rest.find(')');
                if (end == Text::npos)
                    return {};
                rest = trim(rest.substr(end + 1));
            }
            break;
        case Proto:
            found = one_of(word, {"message", "enum", "service", "rpc"});
            level = word == "rpc" ? 2 : 1;
            break;
        case CFamily:
        case Other:
            found = one_of(word, {"class", "struct", "enum", "interface", "protocol", "record", "module",
                                  "def", "fun", "func", "fn"});
            if (word == "enum" && rest.starts_with("class "))
                rest = trim(rest.substr(6));
            break;
        default:
            return {};
        }
        if (found) {
            auto name = identifier(rest);
            return name.empty() ? string{} : string(word) + " " + string(name);
        }
        if (!one_of(word, {"pub", "public", "private", "protected", "static", "async", "final", "const",
                           "internal", "open", "data", "sealed", "export", "default", "declare", "abstract",
                           "unsafe", "extern", "\"C\""}))
            return lang == CFamily ? function_name(line) : "";
        line = rest;
    }
    return {};
}
} // namespace

Outline preview_outline(Text path, Text source) {
    Outline result;
    auto lang = language(path);
    if (lang == Language::Plain || source.empty() || source.size() > 1024 * 1024 ||
        !g_utf8_validate(source.data(), source.size(), nullptr))
        return result;
    if (source.starts_with("\xef\xbb\xbf"))
        source.remove_prefix(3);
    Fence fence;
    for (int row = 1; !source.empty(); ++row) {
        auto line = source.substr(0, source.find('\n'));
        source.remove_prefix(min(source.size(), line.size() + 1));
        int level = 1;
        string label;
        if (lang == Language::Markdown)
            label = fence.heading(line, level);
        else {
            auto indent = line.find_first_not_of(" \t");
            if (indent > 4 || line.size() > 320)
                continue;
            level = indent ? 2 : 1;
            label = symbol(lang, trim(line), level);
        }
        if (label.empty())
            continue;
        auto *end = label.data();
        for (int n = 0; *end && n < 80; ++n) {
            if (*end == '\t')
                *end = ' ';
            if (unsafe(g_utf8_get_char(end))) {
                end = label.data();
                break;
            }
            end = g_utf8_next_char(end);
        }
        if (end == label.data())
            continue;
        label.resize(end - label.data());
        if (result.items.size() == Outline::limit) {
            result.truncated = true;
            break;
        }
        result.items.push_back({row, level, std::move(label)});
    }
    return result;
}
} // namespace temper::local
