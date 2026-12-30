#include "vim_picker.hpp"
#include "file_access.hpp"
#include <algorithm>
#include <charconv>
#include <sstream>
#include <sys/stat.h>
#include <unordered_map>

namespace temper::vim {
namespace {
using namespace std;
namespace fs = std::filesystem;

struct Mode {
    char prefix;
    Source kind;
    const char *name;
};
constexpr Mode modes[]{{'&', Source::Quickfix, "Quickfix"},
                       {'%', Source::Buffers, "Buffers"},
                       {'~', Source::Windows, "Windows"},
                       {'=', Source::Problems, "Location list"},
                       {',', Source::Edits, "Recent edits"},
                       {'\'', Source::Recent, "Recent files"},
                       {'[', Source::FileIssues, "Diagnostics in this file"},
                       {'@', Source::Document, "Document symbols"},
                       {'#', Source::Workspace, "Project symbols"}};

bool number(string_view s, int &n) {
    if (s.empty() || s.size() > 10)
        return false;
    auto end = s.data() + s.size();
    auto r = from_chars(s.data(), end, n);
    return r.ec == errc{} && r.ptr == end && n > 0;
}

bool safe_text(string_view s) {
    if (s.size() > 1024 || !g_utf8_validate(s.data(), s.size(), nullptr))
        return false;
    for (auto p = s.data(); p < s.data() + s.size(); p = g_utf8_next_char(p))
        if (local::unsafe(g_utf8_get_char(p)))
            return false;
    return true;
}
} // namespace

Source source(char prefix) {
    if (prefix == '*')
        return Source::Related;
    for (auto &m : modes)
        if (m.prefix == prefix)
            return m.kind;
    return Source::None;
}

const char *source_name(Source kind) {
    if (kind == Source::Related)
        return "Related files";
    if (kind == Source::GitHunks)
        return "Git hunks";
    for (auto &m : modes)
        if (m.kind == kind)
            return m.name;
    return "Quick open";
}

Choices decode_choices(unsigned snapshot, string_view payload) {
    auto invalid = [] { return Choices{{}, "Invalid list from Vim"}; };
    if (!snapshot || payload.empty() || payload.size() > 256 * 1024 ||
        (payload.front() != '0' && payload.front() != '1'))
        return invalid();
    Choices result;
    result.capped = payload.front() == '1';
    payload.remove_prefix(1);
    auto field = [&]() -> string_view {
        if (!payload.starts_with('\t'))
            return {};
        payload.remove_prefix(1);
        auto value = payload.substr(0, payload.find('\t'));
        payload.remove_prefix(value.size());
        return value;
    };
    for (unsigned slot = 1; !payload.empty(); ++slot) {
        Target t;
        if (slot > 500 || !number(field(), t.line) || !number(field(), t.column))
            return invalid();
        t.path = field();
        if (payload.empty() || t.path.empty() || t.path.size() > 4095)
            return invalid();
        auto detail = field();
        if (!local::valid_path(t.path) || !safe_text(detail)) {
            ++result.skipped;
            continue;
        }
        t.text = detail;
        t.snapshot = snapshot;
        t.slot = slot;
        result.items.push_back(std::move(t));
    }
    return result;
}

void project_only(const string &root, Choices &choices) {
    // Check a repeated diagnostic path just once. Do this off the UI thread.
    unordered_map<string, bool> allowed;
    for (auto &item : choices.items) {
        auto [entry, first] = allowed.try_emplace(item.path, false);
        if (!first || !local::valid_path(item.path))
            continue;
        auto relative = fs::path(item.path).lexically_relative(root);
        if (relative.empty() || *relative.begin() == "..")
            continue;
        local::Fd fd{local::lookup(item.path)};
        struct stat st{};
        entry->second = fd.fd >= 0 && !fstat(fd.fd, &st) && S_ISREG(st.st_mode);
    }
    choices.skipped += erase_if(choices.items, [&](const Target &item) { return !allowed.at(item.path); });
}

vector<size_t> filter_choices(const Choices &choices, const string &root, string query) {
    istringstream words(local::fold(query));
    vector<string> terms;
    for (string term; words >> term;)
        terms.push_back(std::move(term));
    vector<size_t> hits;
    for (size_t i = 0; i < choices.items.size(); ++i) {
        const auto &item = choices.items[i];
        if (!terms.empty()) {
            string text = local::fold(fs::path(item.path).lexically_relative(root).string() + ":" +
                                      to_string(item.line) + ":" + to_string(item.column) + " " + item.text);
            if (!all_of(terms.begin(), terms.end(),
                        [&](const string &term) { return text.find(term) != string::npos; }))
                continue;
        }
        hits.push_back(i);
    }
    return hits;
}
} // namespace temper::vim
