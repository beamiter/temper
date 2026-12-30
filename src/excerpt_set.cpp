#include "excerpt.hpp"

#include <algorithm>
#include <glib.h>
#include <map>
#include <stdexcept>
#include <string_view>

namespace temper::excerpt {
namespace {
using namespace std;
constexpr size_t capacity = 8, limit = 64 * 1024;

string label(size_t index) {
    return "Excerpt " + to_string(index + 1);
}
string count_text(size_t n) {
    return to_string(n) + (n == 1 ? " excerpt" : " excerpts");
}

bool same_range(const Segment &a, const Segment &b) {
    return a.path == b.path && a.first == b.first && a.last == b.last;
}

// Every range from a file uses the same fresh snapshot for one operation.
// Keep a failed read too, so pruning cannot keep only part of an unreadable file.
struct Sources {
    struct Snapshot {
        string source, error;
    };
    map<string, Snapshot> files;

    const string &get(const string &path) {
        auto [it, inserted] = files.try_emplace(path);
        auto &snapshot = it->second;
        if (inserted) {
            try {
                snapshot.source = read(path);
            } catch (const runtime_error &e) {
                snapshot.error = e.what();
                throw;
            }
        }
        if (!snapshot.error.empty())
            throw runtime_error(snapshot.error);
        return snapshot.source;
    }

    void check(const Segment &part) {
        if (select(part.path, get(part.path), part.first, part.last) != part)
            throw runtime_error("Source lines have changed. Reload the file and select them again.");
    }
};

void append(string &result, const string &piece, string_view separator) {
    if (!result.empty())
        result += separator;
    result += piece;
    if (result.size() > limit)
        throw runtime_error("The collection exceeds 64 KiB including headings and separators.");
}

string bundle(const Collection &items, bool links = false) {
    string result;
    for (size_t i = 0; i < items.size(); ++i) {
        try {
            append(result, links ? link(items[i]) : markdown(items[i]), links ? "\n" : "\n\n");
        } catch (const runtime_error &e) {
            throw runtime_error(label(i) + " · " + e.what());
        }
    }
    return result;
}

// Only relocate a changed segment. A repeated but still valid range is kept.
// Compare complete lines, including blank lines and overlapping candidates.
Segment relocate(const Segment &part, const string &source) {
    // Verify the stored shape before using its UTF-8 or line count to relocate.
    markdown(part);
    try {
        if (select(part.path, source, part.first, part.last) == part)
            return part;
    } catch (const runtime_error &) {
        // Deleting lines above the excerpt can put its old end beyond EOF.
    }
    bool blank = true;
    for (auto *p = part.text.c_str(); *p; p = g_utf8_next_char(p))
        if (!g_unichar_isspace(g_utf8_get_char(p))) {
            blank = false;
            break;
        }
    if (blank)
        throw runtime_error("Blank lines cannot be relocated.");
    int match = 0, line = 1;
    for (size_t start = 0; start < source.size(); ++line) {
        size_t end = start + part.text.size();
        if (end <= source.size() && (end == source.size() || source[end] == '\n') &&
            !source.compare(start, part.text.size(), part.text)) {
            // The final LF terminates a line. It does not start an extra empty line.
            if (end < source.size() || !part.text.ends_with('\n')) {
                if (match)
                    throw runtime_error("More than one matching range was found.");
                match = line;
            }
        }
        auto next = source.find('\n', start);
        if (next == string::npos)
            break;
        start = next + 1;
    }
    if (!match)
        throw runtime_error("The original lines were not found.");
    return select(part.path, source, match, match + (part.last - part.first));
}

int file_number(const Collection &items, size_t index) {
    vector<string_view> paths;
    for (size_t i = 0; i <= index; ++i) {
        if (ranges::find(paths, items[i].path) == paths.end())
            paths.emplace_back(items[i].path);
        if (items[i].path == items[index].path)
            return int(paths.size());
    }
    throw runtime_error("Select an existing excerpt.");
}

struct Group {
    int file;
    size_t earliest;
    Segment lines;
};

// Input is already revalidated. Use the verified slices directly, so an
// export can span more than 256 lines even though a stored segment cannot.
vector<Group> merge_ranges(const Collection &items) {
    vector<Group> ordered, groups;
    for (size_t i = 0; i < items.size(); ++i)
        ordered.push_back({file_number(items, i), i, items[i]});
    ranges::sort(ordered, {}, [](const Group &g) { return pair{g.file, g.lines.first}; });
    for (auto &next : ordered) {
        if (groups.empty() || groups.back().file != next.file ||
            next.lines.first > groups.back().lines.last + 1) {
            groups.push_back(std::move(next));
            continue;
        }
        auto &group = groups.back();
        group.earliest = min(group.earliest, next.earliest);
        auto &previous = group.lines;
        if (next.lines.last <= previous.last)
            continue;
        size_t skip = 0;
        for (int i = next.lines.first; i <= previous.last; ++i)
            skip = next.lines.text.find('\n', skip) + 1;
        previous.text += '\n';
        previous.text.append(next.lines.text, skip);
        previous.last = next.lines.last;
    }
    return groups;
}
} // namespace

Result apply(const Collection &items, char key, const Segment *selection) {
    if (items.size() > capacity)
        throw runtime_error("The collection exceeds eight excerpts.");
    Result result{items, {}, {}};
    auto &out = result.items;
    Sources files;
    if (key == 'x' || key == 'y' || key == 'r' || key == 'a') {
        if (!selection)
            throw runtime_error("Select source lines in the preview.");
        if (key == 'y' && !selection->first && !selection->last && selection->text.empty()) {
            files.get(selection->path);
            result.clipboard = link(*selection);
            result.message = "Copied a local file link without a line number.";
            return result;
        }
        files.check(*selection);
        if (key == 'a') {
            auto it = ranges::find_if(out, [&](const auto &part) { return same_range(*selection, part); });
            bool update = it != out.end();
            if (update)
                *it = *selection;
            else {
                if (out.size() == capacity)
                    throw runtime_error("All eight slots are in use. Merge or remove excerpts first.");
                out.push_back(*selection);
            }
            bundle(out);
            result.message =
                string(update ? "Updated" : "Collected") + " · " + count_text(out.size()) + " of 8";
        } else if (key == 'r') {
            if (selection->text.empty())
                throw runtime_error("The selected line is empty.");
            result.clipboard = selection->text;
            result.message = "Copied source lines.";
        } else {
            result.clipboard = key == 'x' ? markdown(*selection) : link(*selection);
            result.message =
                key == 'x' ? "Copied Markdown with the local path." : "Copied a local file link.";
        }
        return result;
    }
    if (key == 'z') {
        out.clear();
        result.message = "Cleared the collection.";
        return result;
    }
    if (key >= '1' && key <= '8') {
        auto i = size_t(key - '1');
        if (i >= items.size())
            throw runtime_error(label(i) + " is not in the collection.");
        try {
            files.check(items[i]);
            result.clipboard = anonymous(items[i], file_number(items, i));
        } catch (const runtime_error &e) {
            throw runtime_error(label(i) + " · " + e.what());
        }
        result.message = label(i) + " copied without directory names in the heading.";
        return result;
    }
    if (items.empty())
        throw runtime_error("No excerpts collected.");
    if (key == 'u') {
        out.pop_back();
        result.message = "Removed the last excerpt · " + count_text(out.size()) + " left";
        return result;
    }
    if (string_view("ilw09ng").find(key) == string_view::npos)
        throw runtime_error("Unknown excerpt shortcut.");

    size_t moved = 0;
    string removed;
    if (key == 'g')
        out.clear();
    for (size_t i = 0; i < items.size(); ++i) {
        const auto &part = items[i];
        try {
            if (key == 'n') {
                auto relocated = relocate(part, files.get(part.path));
                for (size_t j = 0; j < i; ++j)
                    if (same_range(out[j], relocated))
                        throw runtime_error("The new range duplicates excerpt " + to_string(j + 1) + ".");
                moved += !same_range(part, relocated);
                out[i] = std::move(relocated);
            } else
                files.check(part);
        } catch (const runtime_error &e) {
            if (key != 'g')
                throw runtime_error(label(i) + " · " + e.what());
            if (!removed.empty())
                removed += "  ";
            removed += label(i) + " · " + e.what();
            continue;
        }
        if (key == 'g')
            out.push_back(part);
    }
    if (key == 'g') {
        result.message = removed.empty()
                             ? "All excerpts are current."
                             : "Removed " + count_text(items.size() - out.size()) + ". " + removed;
    } else if (key == 'n') {
        bundle(out);
        result.message = "Relocated " + count_text(moved) + ".";
    } else if (key == 'i') {
        result.message = "Checked " + count_text(items.size()) + ". All are current.";
    } else if (key == 'l' || key == 'w') {
        result.clipboard = bundle(items, key == 'l');
        result.message = key == 'l' ? "Copied links with local paths." : "Copied excerpts with local paths.";
    } else if (key == '0') {
        for (const auto &group : merge_ranges(items))
            append(result.clipboard, anonymous(group.lines, group.file), "\n\n");
        result.message = "Copied merged excerpts without directory names in the headings.";
    } else {
        auto groups = merge_ranges(items);
        ranges::sort(groups, {}, &Group::earliest);
        out.clear();
        for (auto &group : groups) {
            if (group.lines.last - group.lines.first >= 256)
                throw runtime_error(label(group.earliest) + " would exceed 256 lines after merging.");
            out.push_back(std::move(group.lines));
        }
        bundle(out);
        result.message = "Merged collection · " + count_text(out.size()) + " left";
    }
    return result;
}
} // namespace temper::excerpt
