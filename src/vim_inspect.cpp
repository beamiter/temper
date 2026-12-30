#include "vim_inspect.hpp"
#include "file_access.hpp"

#include <algorithm>
#include <sstream>

namespace temper::vim {
namespace {
using namespace std;
constexpr string_view spaces = " \t\r\n";
string_view trim(string_view text) {
    auto first = text.find_first_not_of(spaces);
    if (first == string_view::npos)
        return {};
    return text.substr(first, text.find_last_not_of(spaces) - first + 1);
}

// Document choices contain the literal tag name, without a language or kind.
// Match conventional name boundaries, never the path or an enclosing class.
bool test_name(string_view name) {
    auto scope = name.find_last_of(".:");
    if (scope != string_view::npos)
        name.remove_prefix(scope + 1);
    auto separator = [](char c) { return c == '_' || c == '-'; };
    if (name.size() < 4)
        return false;
    if (!g_ascii_strncasecmp(name.data(), "test", 4)) {
        if (name.size() == 4)
            return true;
        auto next = g_utf8_get_char(name.data() + 4);
        if (separator(name[4]) || (g_unichar_isalnum(next) && !g_unichar_islower(next)))
            return true;
    }
    if (name.ends_with('s') || name.ends_with('S'))
        name.remove_suffix(1);
    if (name.size() <= 4)
        return false;
    auto suffix = name.substr(name.size() - 4);
    return !g_ascii_strncasecmp(suffix.data(), "test", 4) &&
           (separator(name[name.size() - 5]) || suffix == "Test");
}
} // namespace

Inspection inspect_query(string_view text) {
    if (!text.starts_with('['))
        return {};
    auto all = trim(text.substr(1));
    string key(all.substr(0, all.find_first_of(spaces)));
    for (auto &c : key)
        c = g_ascii_tolower(c);
    string tail(trim(all.substr(key.size())));
    if (key == "git")
        return {InspectKind::Git, Source::GitHunks, tail, source_name(Source::GitHunks)};
    if (key == "symbol" || key == "symbols")
        return {InspectKind::Symbols, Source::Document, tail, source_name(Source::Document)};
    if (key == "test" || key == "tests")
        return {InspectKind::Tests, Source::Document, tail, "Test symbols"};
    if (key == "error" || key == "errors")
        return {InspectKind::Errors, Source::FileIssues, tail, "Errors in this file"};
    if (key == "warning" || key == "warnings" || key == "warn")
        return {InspectKind::Warnings, Source::FileIssues, tail, "Warnings in this file"};
    return {InspectKind::Issues, Source::FileIssues, string(all), source_name(Source::FileIssues)};
}

vector<size_t> inspect_matches(const Choices &choices, const string &root, const Inspection &query) {
    if (query.kind == InspectKind::None || !choices.error.empty())
        return {};
    if (query.kind == InspectKind::Issues || query.kind == InspectKind::Git)
        return filter_choices(choices, root, query.filter);

    // Scope is already one document. A path like tests/login.py should not
    // match every symbol for "[test login" or every error for "[error login".
    istringstream input(local::fold(query.filter));
    vector<string> terms;
    for (string word; input >> word;)
        terms.push_back(std::move(word));
    vector<size_t> matches;
    for (size_t i = 0; i < choices.items.size(); ++i) {
        string_view text = choices.items[i].text;
        if (query.kind == InspectKind::Tests && !test_name(text))
            continue;
        if (query.kind == InspectKind::Errors || query.kind == InspectKind::Warnings) {
            // Gather() emits <Vim type> followed by two spaces, even if the
            // message is empty. Never infer severity from the prose.
            char type = query.kind == InspectKind::Errors ? 'E' : 'W';
            if (text.size() < 3 || g_ascii_toupper(text.front()) != type || text.substr(1, 2) != "  ")
                continue;
            text.remove_prefix(3);
        }
        if (!terms.empty()) {
            auto folded = local::fold(string(text));
            if (!ranges::all_of(terms, [&](const string &term) { return folded.find(term) != string::npos; }))
                continue;
        }
        matches.push_back(i);
    }
    return matches;
}
} // namespace temper::vim
