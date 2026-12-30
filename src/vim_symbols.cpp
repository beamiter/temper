#include "vim_symbols.hpp"
#include "file_access.hpp"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string_view>
#include <sys/stat.h>
#include <tuple>

namespace temper::project_search {
namespace {
using namespace std;
namespace fs = std::filesystem;
constexpr size_t mib = 1024 * 1024;
constexpr size_t result_limit = 6000, file_limit = 4096, record_limit = 100000;

struct Reader {
    GCancellable *cancel;
    gint64 deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
    size_t remaining = 64 * mib;

    void check() const {
        if (cancel && g_cancellable_is_cancelled(cancel))
            throw runtime_error("Cancelled");
        if (g_get_monotonic_time() >= deadline)
            throw runtime_error("Symbol search time limit reached");
    }

    optional<string> load(const string &path, size_t limit) {
        check();
        local::Fd pinned{local::lookup(path)};
        struct stat st{};
        if (pinned.fd < 0 || fstat(pinned.fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 0 ||
            size_t(st.st_size) > limit)
            return nullopt;
        if (size_t(st.st_size) > remaining) {
            remaining = 0;
            return nullopt;
        }
        remaining -= st.st_size;
        local::Fd fd{
            open(("/proc/self/fd/" + to_string(pinned.fd)).c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC)};
        if (fd.fd < 0)
            return nullopt;
        string data(st.st_size, 0);
        for (size_t n = 0; n < data.size();) {
            check();
            auto count = ::read(fd.fd, data.data() + n, min(data.size() - n, size_t(65536)));
            if (count < 0 && errno == EINTR)
                continue;
            if (count <= 0)
                return nullopt;
            n += count;
        }
        struct stat after{};
        if (fstat(fd.fd, &after) || st.st_size != after.st_size ||
            st.st_mtim.tv_sec != after.st_mtim.tv_sec || st.st_mtim.tv_nsec != after.st_mtim.tv_nsec)
            return nullopt;
        return data;
    }
};

bool safe(string_view s) {
    if (!g_utf8_validate(s.data(), s.size(), nullptr))
        return false;
    for (auto p = s.data(); p < s.data() + s.size(); p = g_utf8_next_char(p))
        if (*p != '\t' && local::unsafe(g_utf8_get_char(p)))
            return false;
    return true;
}

string_view take(string_view &text, char separator) {
    auto pos = text.find(separator);
    auto piece = text.substr(0, pos);
    text.remove_prefix(pos == string_view::npos ? text.size() : pos + 1);
    if (separator == '\n' && pos != string_view::npos && piece.ends_with('\r'))
        piece.remove_suffix(1);
    return piece;
}

// Validate before normalizing: even a path like link/../file must not
// silently become a different name. lookup() later checks every component.
string resolve(const fs::path &base, string_view file) {
    if (file.empty() || file.size() > 4095)
        return {};
    auto path = base / file;
    if (path.native().size() > 4095 || !local::valid_path(path.native()))
        return {};
    path = path.lexically_normal();
    auto relative = path.lexically_relative(base);
    if (relative.empty() || relative == "." || *relative.begin() == "..")
        return {};
    return path.string();
}

struct Tag {
    string_view name;
    string literal;
    int line = 0;
    bool reverse = false, exact = false;
};

// Only numeric fields or anchored literal text can locate a symbol. A
// delimited but unsupported pattern is inert if ctags also supplied line:.
bool address(string_view text, Tag &tag) {
    if (text.empty())
        return false;
    char mark = text.front();
    bool needs_line = false;
    if (mark == '/' || mark == '?') {
        tag.reverse = mark == '?';
        text.remove_prefix(1);
        needs_line = !text.starts_with('^');
        if (!needs_line)
            text.remove_prefix(1);
        while (!text.empty() && text.front() != mark) {
            char c = text.front();
            text.remove_prefix(1);
            if (c == '$' && text.starts_with(mark)) {
                tag.exact = true;
                break;
            }
            if (c == '\\') {
                if (text.empty())
                    return false;
                c = text.front();
                text.remove_prefix(1);
                if (c == 't')
                    c = '\t';
                else if (c != mark && c != '\\' && c != '$' && c != '^')
                    needs_line = true;
            }
            tag.literal += c;
        }
        if (text.empty() || tag.literal.empty())
            return false;
        text.remove_prefix(1);
    } else {
        auto [end, ec] = from_chars(text.data(), text.data() + text.size(), tag.line);
        if (ec != errc() || tag.line <= 0)
            return false;
        text.remove_prefix(end - text.data());
    }
    if (text.empty())
        return !needs_line;
    if (take(text, '\t') != ";\"")
        return false;
    bool seen = false;
    while (!text.empty()) {
        auto field = take(text, '\t');
        if (!field.starts_with("line:"))
            continue;
        int line = 0;
        auto [end, ec] = from_chars(field.data() + 5, field.data() + field.size(), line);
        if (seen || ec != errc() || end != field.data() + field.size() || line <= 0 ||
            (tag.line && tag.line != line))
            return false;
        tag.line = line;
        seen = true;
    }
    return !needs_line || seen;
}

// Avoid landing on the first few letters of a longer identifier.
int column(string_view row, string_view name) {
    auto word = [](const char *p) { return *p == '_' || g_unichar_isalnum(g_utf8_get_char(p)); };
    for (auto at = row.find(name); at != string_view::npos; at = row.find(name, at + 1)) {
        auto end = at + name.size();
        if (at && word(name.data()) && word(g_utf8_prev_char(row.data() + at)))
            continue;
        if (end < row.size() && word(g_utf8_prev_char(name.data() + name.size())) && word(row.data() + end))
            continue;
        return int(at + 1);
    }
    return 0;
}

void collect(const Reader &reader, const string &path, const vector<Tag> &tags, string_view source,
             Results &out) {
    // One pass per file for numeric addresses and full ctags patterns.
    map<string_view, pair<int, int>> hits;
    for (auto &tag : tags)
        if (!tag.line && tag.exact)
            hits.try_emplace(tag.literal);
    vector<string_view> lines;
    if (source.starts_with("\xef\xbb\xbf"))
        source.remove_prefix(3);
    while (!source.empty()) {
        if (lines.size() % 256 == 0)
            reader.check();
        if (lines.size() == 256 * 1024) {
            out.skipped += tags.size();
            return;
        }
        auto line = take(source, '\n');
        lines.push_back(line);
        if (auto it = hits.find(line); it != hits.end()) {
            auto &[first, last] = it->second;
            last = int(lines.size());
            if (!first)
                first = last;
        }
    }

    set<tuple<int, int, string_view>> seen;
    for (auto &tag : tags) {
        reader.check();
        if (out.items.size() >= result_limit) {
            out.capped = true;
            return;
        }
        int line = tag.line;
        if (!line && tag.exact) {
            auto [first, last] = hits.at(tag.literal);
            line = tag.reverse ? last : first;
        } else if (!line) {
            // ctags can truncate long patterns, omitting the final $.
            for (size_t i = 0; i < lines.size(); ++i) {
                if (i % 256 == 0)
                    reader.check();
                auto index = tag.reverse ? lines.size() - i - 1 : i;
                auto row = lines[index];
                if (row.size() <= 32768 && row.starts_with(tag.literal) && column(row, tag.name)) {
                    line = int(index + 1);
                    break;
                }
            }
        }
        if (line < 1 || size_t(line) > lines.size()) {
            ++out.skipped;
            continue;
        }
        auto row = lines[line - 1];
        int col = row.size() <= 32768 && safe(row) ? column(row, tag.name) : 0;
        if (!col) {
            ++out.skipped;
            continue;
        }
        if (seen.emplace(line, col, tag.name).second)
            out.items.push_back({path, line, string(tag.name), col});
    }
}
} // namespace

Results symbols(const string &root, const string &current, GCancellable *cancel) try {
    Reader reader{cancel};
    reader.check();
    if (root.size() > 4095 || !local::valid_path(root))
        return {{}, "Invalid project folder"};
    auto base = fs::path(root).lexically_normal();
    auto document = resolve(base, current);
    if (!current.empty()) {
        if (!current.starts_with('/') || document.empty())
            return {{}, "Choose a document in this project"};
        local::Fd file{local::lookup(document)};
        struct stat st{};
        if (file.fd < 0 || fstat(file.fd, &st) || !S_ISREG(st.st_mode))
            return {{}, "Choose a regular document without symbolic links"};
    }
    auto index = reader.load(base / "tags", 8 * mib);
    if (!index)
        return {{}, "Cannot read project tags. Use a regular tags file up to 8 MiB without symbolic links."};
    reader.remaining = 64 * mib;
    Results result;
    map<string, vector<Tag>> groups;
    string_view records = *index;
    if (records.starts_with("\xef\xbb\xbf"))
        records.remove_prefix(3);
    size_t visited = 0;
    while (!records.empty()) {
        reader.check();
        if (++visited > record_limit) {
            result.capped = true;
            break;
        }
        auto row = take(records, '\n');
        if (row.empty() || row.starts_with("!_TAG_"))
            continue;
        if (row.size() > 16384 || !safe(row)) {
            ++result.skipped;
            continue;
        }
        auto name = take(row, '\t');
        auto path = resolve(base, take(row, '\t'));
        if (!document.empty() && path != document)
            continue;
        Tag tag;
        tag.name = name;
        if (name.empty() || name.size() > 256 || path.empty() || !address(row, tag)) {
            ++result.skipped;
            continue;
        }
        if (!groups.contains(path) && groups.size() >= file_limit) {
            result.capped = true;
            break;
        }
        groups[path].push_back(std::move(tag));
    }
    for (auto &[path, tags] : groups) {
        reader.check();
        if (result.items.size() >= result_limit || !reader.remaining) {
            result.capped = true;
            break;
        }
        auto source = reader.load(path, 2 * mib);
        if (!source || !g_utf8_validate(source->data(), source->size(), nullptr)) {
            result.skipped += tags.size();
            if (!reader.remaining)
                result.capped = true;
            continue;
        }
        collect(reader, path, tags, *source, result);
    }
    if (document.empty())
        ranges::sort(result.items, {},
                     [](const Match &m) { return tie(m.snippet, m.path, m.line, m.column); });
    else
        ranges::sort(result.items, {}, [](const Match &m) { return tie(m.line, m.column, m.snippet); });
    reader.check();
    return result;
} catch (const runtime_error &e) {
    return {{}, e.what()};
}
} // namespace temper::project_search
