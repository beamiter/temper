#include "codex.hpp"
#include <algorithm>
#include <charconv>
#include <glib.h>
#include <map>
#include <optional>

namespace temper::codex {
namespace {
using namespace std;
using SV = string_view;
constexpr size_t max_files = 256, max_reference = 2048, max_absolute = 4096;
constexpr size_t max_messages = 4096, max_mentions = 32768, max_candidates = 131072;
constexpr size_t max_input = 4 * 1024 * 1024;

bool safe(SV value) {
    if (value.empty() || value.starts_with("//") || value.find_first_of("$<>|?#\\") != SV::npos ||
        !g_utf8_validate(value.data(), value.size(), nullptr))
        return false;
    for (auto p = value.data(); p < value.data() + value.size(); p = g_utf8_next_char(p)) {
        auto c = g_utf8_get_char(p);
        if (g_unichar_iscntrl(c) || g_unichar_type(c) == G_UNICODE_FORMAT ||
            (c > 127 && g_unichar_isspace(c)) || c == 0x034f || c == 0x2800 || c == 0x3164 || c == 0xffa0 ||
            c == 0xfffd || (c >= 0x115f && c <= 0x1160) || (c >= 0x17b4 && c <= 0x17b5) ||
            (c >= 0x180b && c <= 0x180f) || (c >= 0x2060 && c <= 0x206f) || (c >= 0xfe00 && c <= 0xfe0f) ||
            (c >= 0xfff0 && c <= 0xfff8) || (c >= 0xe0000 && c <= 0xe0fff))
            return false;
    }
    return true;
}

// Keep this strictly lexical. In particular, never collapse a parent component
// against its predecessor, which could be a symlink on disk.
string clean(SV path) {
    string result;
    while (!path.empty()) {
        auto end = path.find('/');
        auto part = path.substr(0, end);
        if (part == ".." || (part.size() == 4 && !g_ascii_strncasecmp(part.data(), ".git", 4)) ||
            part.starts_with(' ') || part.ends_with(' '))
            return {};
        if (!part.empty() && part != ".") {
            if (!result.empty())
                result += '/';
            result += part;
        }
        if (end == SV::npos)
            break;
        path.remove_prefix(end + 1);
    }
    return result;
}

bool positive(SV digits, int &value) {
    if (digits.empty())
        return false;
    auto result = from_chars(digits.data(), digits.data() + digits.size(), value);
    return result.ec == errc{} && result.ptr == digits.data() + digits.size() && value > 0;
}

bool position(SV path, SV tail, Mention &at) {
    auto sep = tail.find_first_of(":-");
    if (!positive(tail.substr(0, sep), at.line))
        return false;
    if (sep == SV::npos)
        return true;
    if (tail[sep] == ':')
        return positive(tail.substr(sep + 1), at.column);
    // As in local_reference, do not reinterpret a host:port-range or
    // compiler-style file(3,5):7-9 as a line range.
    auto slash = path.rfind('/');
    if (slash == SV::npos)
        return false;
    auto leaf = path.substr(slash + 1);
    if (leaf.ends_with(')') && leaf.find('(') != SV::npos)
        return false;
    return positive(tail.substr(sep + 1), at.last) && at.last >= at.line;
}

enum class Kind { Explicit, Code, Bare };
struct Token {
    SV raw;
    Kind kind;
    SV suffix{};
};

bool plausible(SV path, Kind kind) {
    if (kind == Kind::Explicit)
        return true;
    if (kind == Kind::Bare && path.find_first_of("='\"@*()[]{}") != SV::npos)
        return false;
    if (auto slash = path.find('/'); slash != SV::npos) {
        auto host = path.substr(0, slash);
        return !host.starts_with("www.") && !host.ends_with(".com") && !host.ends_with(".org") &&
               !host.ends_with(".net");
    }
    for (auto name : {"Makefile", "Dockerfile", "LICENSE", "README", "CHANGELOG", "Gemfile", "Rakefile",
                      "Jenkinsfile", "CMakeLists.txt", "Justfile", "Cargo.lock"})
        if (path == name)
            return true;
    auto dot = path.rfind('.');
    if (dot == SV::npos || dot + 1 == path.size())
        return false;
    auto ext = path.substr(dot + 1);
    if (ext.size() > 24 || !g_ascii_isalpha(ext.front()))
        return false;
    if (kind == Kind::Code || !dot)
        return true;
    // Bare prose often contains version numbers, domains and dotted symbols.
    static constexpr SV extensions =
        " c cc cpp cxx h hh hpp hxx m mm rs go py pyi rb java kt kts scala swift cs php lua dart "
        "js jsx ts tsx mjs cjs vue svelte html htm css scss less sql sh bash fish zsh ps1 bat cmd "
        "md markdown txt rst org adoc yaml yml toml json jsonl jsonc xml csv tsv ini conf cfg lock "
        "log env patch diff proto cmake gradle properties svg png jpg jpeg gif webp pdf ipynb ";
    string suffix = " ";
    for (char c : ext)
        suffix += g_ascii_tolower(c);
    return extensions.find(suffix + ' ') != SV::npos;
}

string relative(SV root, Token token, Mention &at) {
    auto raw = token.raw;
    if (raw.size() + token.suffix.size() > max_reference || !safe(raw))
        return {};
    auto colon = raw.find(':');
    auto name = raw.substr(0, colon);
    auto suffix = colon == SV::npos ? token.suffix : raw.substr(colon);
    if (name.empty() || name.ends_with('/') || name.ends_with("/.") || !plausible(name, token.kind) ||
        (colon != SV::npos && !token.suffix.empty()) ||
        (!suffix.empty() && !position(name, suffix.substr(1), at)))
        return {};
    auto path = clean(name);
    if (name.starts_with('/')) {
        if (!path.starts_with(root))
            return {};
        path.erase(0, root.size());
    }
    if (path.empty() || path.starts_with('-') || path.starts_with('~') ||
        1 + root.size() + path.size() + suffix.size() > max_absolute)
        return {};
    return path;
}

size_t separator(SV text) {
    if (SV(" \t\r,;").find(text.front()) != SV::npos)
        return 1;
    if (static_cast<unsigned char>(text.front()) >= 0xe0)
        for (auto punctuation : {"。", "，", "；", "：", "、", "（", "）", "？", "！"})
            if (text.starts_with(punctuation))
                return SV(punctuation).size();
    return 0;
}

// Single pass over one line. Markdown labels never become references: only
// the destination is considered, even if the link points outside the project.
void tokens(SV line, vector<Token> &out) {
    while (!line.empty()) {
        if (auto skip = separator(line)) {
            line.remove_prefix(skip);
            continue;
        }
        if (line.starts_with('(') || line.starts_with('{')) {
            line.remove_prefix(1);
            continue;
        }
        if (line.starts_with("!["))
            line.remove_prefix(1);
        if (line.starts_with('[')) {
            auto close = line.find(']');
            if (close == SV::npos)
                return;
            auto label = line.substr(1, close - 1);
            line.remove_prefix(close + 1);
            if (!line.starts_with('(')) {
                out.push_back({label, Kind::Bare});
                continue;
            }
            size_t i = 1, depth = 1;
            for (; i < line.size() && depth; ++i) {
                if (line[i] == '(')
                    ++depth;
                else if (line[i] == ')')
                    --depth;
            }
            if (depth)
                return;
            auto path = line.substr(1, i - 2);
            if (path.ends_with('"') || path.ends_with('\'')) {
                auto title = path.substr(0, path.size() - 1).rfind(path.back());
                if (title != SV::npos && title && path[title - 1] == ' ')
                    path = path.substr(0, title - 1);
            }
            if (path.starts_with('<') && path.ends_with('>'))
                path = path.substr(1, path.size() - 2);
            out.push_back({path, Kind::Explicit});
            line.remove_prefix(i);
            continue;
        }
        if (line.starts_with("```") || line.starts_with("~~~"))
            return;
        auto first = line.front();
        if (first == '`' || first == '"' || first == '\'') {
            auto close = line.find(first, 1);
            if (close == SV::npos)
                return;
            auto path = line.substr(1, close - 1);
            line.remove_prefix(close + 1);
            // Common inline shell examples contain arguments, not one
            // filename. The span cannot contain another backtick.
            if (first == '`' &&
                (path.starts_with("git ") || path.starts_with("cat ") || path.starts_with("rg ") ||
                 path.starts_with("python ") || path.starts_with("vim ") || path.starts_with("cd "))) {
                tokens(path, out);
                continue;
            }
            SV suffix;
            if (line.size() > 1 && line.front() == ':' && g_ascii_isdigit(line[1])) {
                suffix = line.substr(0, line.find_first_not_of("0123456789:-"));
                line.remove_prefix(suffix.size());
            }
            out.push_back({path, Kind::Code, suffix});
            continue;
        }
        size_t end = 0;
        while (end < line.size() && line[end] != '[' && line[end] != '`' && !separator(line.substr(end)))
            ++end;
        auto token = line.substr(0, end);
        line.remove_prefix(token.size());
        // A bare position may end a question. A query string, quoted
        // literal or Markdown destination is never stripped this way.
        if (token.size() > 1 && (token.ends_with('?') || token.ends_with('!')) &&
            token.find(':') != SV::npos && g_ascii_isdigit(token[token.size() - 2]))
            token.remove_suffix(1);
        if (token.ends_with(':') ||
            (token.ends_with('.') && !token.ends_with("/.") && !token.ends_with("..")))
            token.remove_suffix(1);
        while (!token.empty() && SV(")}").find(token.back()) != SV::npos)
            token.remove_suffix(1);
        if (token.size() >= 4 && token.starts_with("**") && token.ends_with("**"))
            token = token.substr(2, token.size() - 4);
        if (token.size() <= max_reference && plausible(token.substr(0, token.find(':')), Kind::Bare))
            out.push_back({token, Kind::Bare});
    }
}
} // namespace

Index index_files(const string &project, const vector<Message> &messages) {
    Index result;
    if (!project.starts_with('/') || project.size() > max_absolute || !safe(project) ||
        project.find(':') != string::npos)
        return result;
    auto root = clean(project);
    if (root.empty())
        return result;
    root += '/';
    map<string, size_t> positions;
    size_t mentions = 0, budget = max_input, attempts = max_candidates;
    auto add = [&](Token token, size_t message) {
        Mention at{message};
        auto path = relative(root, token, at);
        if (path.empty())
            return;
        auto it = positions.find(path);
        if (it == positions.end()) {
            if (positions.size() == max_files) {
                result.truncated = true;
                return;
            }
            it = positions.emplace(path, result.files.size()).first;
            result.files.push_back({std::move(path), {}});
        }
        auto &list = result.files[it->second].mentions;
        if (!list.empty() && list.back().message == message) {
            if (!list.back().line && at.line)
                list.back() = at;
        } else {
            list.push_back(at);
            ++mentions;
        }
    };
    auto stop = messages.size() > max_messages ? messages.size() - max_messages : 0;
    result.truncated = stop != 0;
    vector<Token> refs;
    for (size_t i = messages.size(); i > stop;) {
        const auto &message = messages[--i];
        refs.clear();
        if (message.role == "user" || message.role == "assistant") {
            SV text = message.text;
            if (text.size() > budget || text.size() > 256 * 1024)
                result.truncated = true;
            else {
                budget -= text.size();
                while (!text.empty()) {
                    auto end = text.find('\n');
                    tokens(text.substr(0, end), refs);
                    if (end == SV::npos)
                        break;
                    text.remove_prefix(end + 1);
                }
            }
        }
        while (!refs.empty() && attempts && mentions < max_mentions) {
            --attempts;
            add(refs.back(), i);
            refs.pop_back();
        }
        for (auto p = message.paths.rbegin(); p != message.paths.rend(); ++p) {
            if (!attempts || mentions == max_mentions || p->size() > budget) {
                result.truncated = true;
                break;
            }
            --attempts;
            budget -= p->size();
            add({*p, Kind::Explicit}, i);
        }
        if (!attempts || mentions == max_mentions) {
            result.truncated |= i != stop || !refs.empty();
            break;
        }
    }
    for (auto &file : result.files)
        ranges::reverse(file.mentions);
    return result;
}

string location(const Mention &at) {
    if (at.line <= 0)
        return {};
    auto value = ":" + to_string(at.line);
    if (at.last >= at.line)
        return value + "-" + to_string(at.last);
    if (at.column > 0)
        return value + ":" + to_string(at.column);
    return value;
}
} // namespace temper::codex
