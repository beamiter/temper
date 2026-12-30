#include "vim_related.hpp"
#include "file_access.hpp"
#include <algorithm>
#include <iterator>
#include <set>
#include <string_view>
#include <tuple>

namespace temper::project_search {
namespace {
using namespace std;
namespace fs = std::filesystem;

bool clean(const string &path) {
    if (path.size() > 4095 || path.find("//") != string::npos || !local::valid_path(path))
        return false;
    for (const auto &part : fs::path(path))
        if (part == "." || part == ".git" || part.native().size() > 255)
            return false;
    return true;
}

bool one_of(string_view value, initializer_list<string_view> choices) {
    return ranges::find(choices, value) != choices.end();
}

// Require a separator or a case boundary. "contest" is not a test of "con".
bool test_stem(string &stem) {
    for (string_view prefix : {"test_", "test-", "spec_", "spec-"})
        if (stem.size() > prefix.size() && !g_ascii_strncasecmp(stem.c_str(), prefix.data(), prefix.size())) {
            stem.erase(0, prefix.size());
            return true;
        }
    for (string_view suffix : {"_test", "-test", ".test", "_tests", "-tests", ".tests", "_spec", "-spec",
                               ".spec", "Test", "Tests", "Spec"}) {
        if (stem.size() <= suffix.size())
            continue;
        auto pos = stem.size() - suffix.size();
        if (g_ascii_isupper(suffix.front()) ? stem.ends_with(suffix)
                                            : !g_ascii_strcasecmp(stem.c_str() + pos, suffix.data())) {
            stem.resize(pos);
            return true;
        }
    }
    if (stem.size() > 4 && stem.starts_with("Test") && g_ascii_isupper(stem[4])) {
        stem.erase(0, 4);
        return true;
    }
    return false;
}

enum class Kind { Source, Header, Test, Documentation, Related };
struct Name {
    string key, ext, module;
    Kind kind;
    explicit Name(const fs::path &relative) {
        auto stem = relative.stem().string();
        ext = local::fold(relative.extension().string());
        bool test = test_stem(stem);
        key = local::fold(stem);
        // Adjacent and mirrored trees belong together, e.g. src/net/foo.cpp,
        // include/net/foo.hpp and tests/net/foo_test.cpp.
        for (const auto &part : relative.parent_path()) {
            auto dir = local::fold(part.string());
            if (one_of(dir, {"test", "tests", "__tests__", "spec", "specs"}))
                test = true;
            else if (!one_of(dir, {"src", "source", "include", "lib", "doc", "docs"}))
                module += "/" + dir;
        }
        if (one_of(ext, {".md", ".mdx", ".markdown", ".rst", ".adoc", ".asciidoc", ".txt"}))
            kind = Kind::Documentation;
        else if (test)
            kind = Kind::Test;
        else if (one_of(ext, {".h", ".hh", ".hpp", ".hxx", ".inl", ".ipp", ".tpp", ".cuh", ".pyi"}))
            kind = Kind::Header;
        else if (one_of(ext, {".c",     ".cc", ".cpp", ".cxx", ".cu", ".m",   ".mm",   ".rs",
                              ".go",    ".py", ".js",  ".jsx", ".ts", ".tsx", ".java", ".kt",
                              ".swift", ".rb", ".cs",  ".php", ".sh", ".lua", ".vue"}))
            kind = Kind::Source;
        else
            kind = Kind::Related;
    }
};

int priority(Kind from, Kind to) {
    if ((from == Kind::Source && to == Kind::Header) || (from != Kind::Source && to == Kind::Source))
        return 0;
    if (to == Kind::Test && from != Kind::Test)
        return 1;
    if (from != to)
        return 2;
    return 3;
}
} // namespace

Results related_files(const string &root, const string &current, const Results &index) {
    Results out{{}, index.error, index.capped, index.skipped};
    if (!out.error.empty())
        return out;
    const string prefix = root.ends_with('/') ? root : root + "/";
    auto valid = [&](const string &path) {
        return path.starts_with(prefix) && !path.ends_with('/') && clean(path);
    };
    if (!clean(root) || !valid(current))
        return {{}, "Open a local file in this project to find related files."};
    const Name source(current.substr(prefix.size()));
    const auto parent = fs::path(current).parent_path();
    constexpr string_view labels[]{"Source", "Header", "Test", "Documentation", "Related"};
    struct Candidate {
        tuple<bool, int, bool, bool> rank;
        string_view path;
        Kind kind;
        auto operator<=>(const Candidate &) const = default;
    };
    // Keep only the best matches. A late sibling can outrank 500 distant
    // files, and duplicate index rows must not crowd out another result.
    set<Candidate> matches;
    for (const auto &item : index.items) {
        if (item.line || item.column || !item.snippet.empty() || !valid(item.path)) {
            ++out.skipped;
            continue;
        }
        if (item.path == current)
            continue;
        Name name(item.path.substr(prefix.size()));
        if (name.key != source.key)
            continue;
        matches.insert({{name.module != source.module, priority(source.kind, name.kind),
                         name.ext != source.ext, fs::path(item.path).parent_path() != parent},
                        item.path,
                        name.kind});
        if (matches.size() > 500) {
            out.capped = true;
            matches.erase(prev(matches.end()));
        }
    }
    for (const auto &match : matches)
        out.items.push_back({string(match.path), 0, string(labels[static_cast<size_t>(match.kind)])});
    return out;
}
} // namespace temper::project_search
