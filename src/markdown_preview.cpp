#include "markdown_preview.hpp"
#include "file_access.hpp"
#include "markdown_syntax.hpp"
#include "preview_outline.hpp"

namespace temper::local::markdown {
namespace {
using namespace std;
using syntax::Text;
using syntax::trim;
constexpr size_t max_source = 1024 * 1024, max_blocks = 512;
constexpr size_t max_columns = 24, max_rows = 128, max_cells = 1024;

// Match the source buffer, including the spelling of visible control escapes.
// Only CRLF is a line ending. A bare CR must not disappear from copied code.
string display(Text text) {
    string result;
    result.reserve(text.size());
    const auto *end = text.data() + text.size();
    for (auto *p = text.data(); p < end; p = g_utf8_next_char(p)) {
        auto c = g_utf8_get_char(p);
        if (c == '\r' && p + 1 < end && p[1] == '\n')
            continue;
        if (c != '\n' && c != '\t' && unsafe(c)) {
            char escaped[20];
            int n = g_snprintf(escaped, sizeof escaped, "\\u{%04X}", c);
            result.append(escaped, n);
        } else
            result.append(p, g_utf8_next_char(p) - p);
    }
    return result;
}

// No per-line allocation even for a file consisting entirely of newlines.
struct Lines {
    Text rest;
    int number = 1;
    Text peek() const { return rest.substr(0, rest.find('\n')); }
    Text pop() {
        auto line = peek();
        rest.remove_prefix(min(rest.size(), line.size() + 1));
        ++number;
        return line;
    }
    Text taken_since(Text begin) const {
        auto region = begin.substr(0, begin.size() - rest.size());
        if (region.ends_with('\n'))
            region.remove_suffix(1);
        return region;
    }
};

void code(Block &block, Lines &lines, syntax::Fence opening) {
    block.kind = Kind::Code;
    auto tag = opening.info;
    size_t length = 0;
    for (int i = 0; i < 24 && length < tag.size(); ++i) {
        auto *p = tag.data() + length;
        if (g_unichar_isspace(g_utf8_get_char(p)))
            break;
        length += g_utf8_next_char(p) - p;
    }
    block.info = tag.substr(0, length);
    auto begin = lines.rest;
    while (!lines.rest.empty()) {
        if (syntax::fence(lines.peek()).closes(opening)) {
            block.text = lines.taken_since(begin);
            lines.pop();
            return;
        }
        lines.pop();
    }
    block.text = begin; // An unterminated fence runs to EOF, including a final LF.
}

bool rule(Text text) {
    char marker = text.front();
    if (marker != '-' && marker != '*' && marker != '_')
        return false;
    size_t n = 0;
    for (char c : text) {
        if (c == marker)
            ++n;
        else if (c != ' ' && c != '\t')
            return false;
    }
    return n >= 3;
}

void item(Block &b, Text line) {
    auto indent = line.find_first_not_of(' ');
    if (indent > 3)
        return;
    auto s = line.substr(indent);
    if (s.front() == '-' || s.front() == '*' || s.front() == '+') {
        if (s.size() < 2 || (s[1] != ' ' && s[1] != '\t'))
            return;
        s.remove_prefix(1);
        s.remove_prefix(min(s.size(), s.find_first_not_of(" \t")));
        if (s.starts_with("[ ] ") || s.starts_with("[x] ") || s.starts_with("[X] ")) {
            b.kind = Kind::Task;
            b.checked = s[1] != ' ';
            s.remove_prefix(4);
        } else
            b.kind = Kind::Bullet;
        b.text = s;
    } else {
        auto n = s.find_first_not_of("0123456789");
        if (!n || n > 6 || n + 1 >= s.size() || (s[n] != '.' && s[n] != ')') ||
            (s[n + 1] != ' ' && s[n + 1] != '\t'))
            return;
        b.kind = Kind::Ordered;
        b.info = s.substr(0, n + 1);
        b.text = trim(s.substr(n + 1));
    }
}

Text inner(Text line) {
    auto s = trim(line);
    if (s.starts_with('|'))
        s.remove_prefix(1);
    if (s.ends_with('|'))
        s.remove_suffix(1);
    return s;
}
bool divider(Text line) {
    if (line.find('|') == Text::npos)
        return false;
    auto s = inner(line);
    while (true) {
        auto end = s.find('|');
        auto cell = trim(s.substr(0, end));
        if (cell.starts_with(':'))
            cell.remove_prefix(1);
        if (cell.ends_with(':'))
            cell.remove_suffix(1);
        if (cell.size() < 3 || cell.find_first_not_of('-') != Text::npos)
            return false;
        if (end == Text::npos)
            return true;
        s.remove_prefix(end + 1);
    }
}

void table(Block &b, Lines &lines, Text begin, size_t &cells) {
    // Check shape and the whole-document budget before allocating any cells.
    // Keep a malformed/wide table verbatim instead of dropping surplus fields.
    auto columns = [](Text row) { return size_t(ranges::count(inner(row), '|')) + 1; };
    Lines input{begin};
    size_t width = columns(input.peek());
    size_t divider_width = columns(lines.pop());
    bool ok = width <= max_columns && width == divider_width;
    size_t height = 1;
    while (!lines.rest.empty()) {
        auto row = lines.peek();
        int level = 0;
        if (row.find('|') == Text::npos || syntax::fence(row).marker || !syntax::heading(row, level).empty())
            break;
        if (columns(row) > width)
            ok = false;
        ++height;
        lines.pop();
    }
    if (!ok || height > max_rows + 1 || height * width > max_cells - cells) {
        b.kind = Kind::Code;
        b.text = lines.taken_since(begin);
        return;
    }
    b.kind = Kind::Table;
    cells += height * width;
    b.rows.resize(height);
    for (size_t i = 0; i < height; ++i) {
        if (i == 1)
            input.pop(); // separator
        auto row = inner(input.pop());
        b.rows[i].resize(width);
        for (auto &cell : b.rows[i]) {
            auto end = row.find('|');
            cell = trim(row.substr(0, end));
            if (end == Text::npos)
                break;
            row.remove_prefix(end + 1);
        }
    }
}
} // namespace

bool supported(Text path) {
    auto name = preview_language_hint(path);
    auto dot = name.rfind('.');
    return dot != Text::npos && dot && syntax::extension(name.substr(dot + 1));
}

Blocks parse(Text source) {
    if (source.empty() || source.size() > max_source ||
        !g_utf8_validate(source.data(), source.size(), nullptr))
        return {};
    if (source.starts_with("\xef\xbb\xbf"))
        source.remove_prefix(3);
    auto safe = display(source);
    Lines lines{safe};
    Blocks result;
    size_t cells = 0;
    while (!lines.rest.empty()) {
        auto begin = lines.rest;
        Block b;
        b.first = lines.number;
        auto line = lines.pop();
        auto t = trim(line);
        if (t.empty())
            continue;
        if (result.size() == max_blocks) {
            b.kind = Kind::Code;
            b.text = begin;
            b.last = b.first + int(ranges::count(begin, '\n')) - begin.ends_with('\n');
            result.push_back(std::move(b));
            break;
        }
        if (auto fence = syntax::fence(line); fence.marker)
            code(b, lines, fence);
        else if (auto title = syntax::heading(line, b.level); !title.empty()) {
            b.kind = Kind::Heading;
            b.text = title;
        } else if (rule(t))
            b.kind = Kind::Rule;
        else if (line.find('|') != Text::npos && divider(lines.peek()))
            table(b, lines, begin, cells);
        else if (t.starts_with('>')) {
            b.kind = Kind::Quote;
            t.remove_prefix(1);
            if (t.starts_with(' '))
                t.remove_prefix(1);
        } else
            item(b, line);
        b.last = lines.number - 1;
        if (b.kind == Kind::Paragraph || b.kind == Kind::Quote) {
            auto content = b.kind == Kind::Paragraph ? line : t;
            if (!result.empty() && result.back().kind == b.kind && result.back().last + 1 == b.first) {
                auto &previous = result.back();
                previous.text += '\n';
                previous.text += content;
                previous.last = b.last;
                continue;
            }
            b.text = content;
        }
        result.push_back(std::move(b));
    }
    return result;
}

std::vector<Run> runs(Text text) {
    if (text.empty() || text.size() > 8 * max_source || !g_utf8_validate(text.data(), text.size(), nullptr))
        return {};
    auto safe = display(text);
    Text all = safe;
    constexpr size_t max_runs = 256;
    if (all.size() > 64 * 1024)
        return {{Style::Plain, std::move(safe)}};
    vector<Run> out;
    size_t plain = 0;
    Lines lines{all};
    while (!lines.rest.empty()) {
        auto line = lines.pop();
        for (size_t i = 0; i < line.size();) {
            i = line.find_first_of("`*~_<[{:", i);
            if (i == Text::npos)
                break;
            Text tail = line.substr(i);
            // Leave HTML/MDX fragments, links and URLs literal. Code spans
            // encountered before these markers still own their entire body.
            if (tail.front() == '<' || tail.front() == '{')
                break;
            if (tail.front() == '[') {
                auto end = tail.find(']');
                if (end == Text::npos)
                    break;
                if (tail.substr(end + 1).starts_with('('))
                    end = tail.find(')', end + 2);
                if (end == Text::npos)
                    break;
                i += end + 1;
                continue;
            }
            if (tail.front() == ':') {
                if (tail.starts_with("://"))
                    i = line.find_first_of(" \t", i);
                else
                    ++i;
                continue;
            }
            Text marker;
            Style style;
            if (tail.starts_with("`")) {
                marker = "`";
                style = Style::Code;
            } else if (tail.starts_with("**") || tail.starts_with("__")) {
                marker = tail.substr(0, 2);
                style = Style::Bold;
            } else if (tail.starts_with("~~")) {
                marker = "~~";
                style = Style::Strike;
            } else if (tail.starts_with('*') && !tail.starts_with("* ")) {
                marker = "*";
                style = Style::Italic;
            } else {
                ++i;
                continue;
            }
            auto end = tail.find(marker, marker.size());
            if (end == Text::npos || end == marker.size() ||
                (style == Style::Italic && tail[end - 1] == ' ')) {
                ++i;
                continue;
            }
            if (out.size() + 3 > max_runs)
                return {{Style::Plain, std::move(safe)}};
            size_t start = size_t(tail.data() - all.data());
            if (start > plain)
                out.push_back({Style::Plain, string(all.substr(plain, start - plain))});
            out.push_back({style, string(tail.substr(marker.size(), end - marker.size()))});
            plain = start + end + marker.size();
            i += end + marker.size();
        }
    }
    if (plain < all.size())
        out.push_back({Style::Plain, string(all.substr(plain))});
    return out;
}
} // namespace temper::local::markdown
