#pragma once
#include <algorithm>
#include <glib.h>
#include <string_view>

// The outline and rendered preview must agree on which lines are headings,
// especially inside examples that quote shorter Markdown fences.
namespace temper::local::markdown::syntax {
using Text = std::string_view;

inline bool extension(Text ext) {
    for (Text name : {"md", "markdown", "mdx"})
        if (ext.size() == name.size() && !g_ascii_strncasecmp(ext.data(), name.data(), ext.size()))
            return true;
    return false;
}

inline Text trim(Text s) {
    auto first = s.find_first_not_of(" \t");
    return first == Text::npos ? Text{} : s.substr(first, s.find_last_not_of(" \t") - first + 1);
}

struct Fence {
    char marker{};
    size_t width{};
    Text info;

    bool closes(const Fence &open) const {
        return marker && marker == open.marker && width >= open.width && info.empty();
    }
};

inline Fence fence(Text line) {
    auto indent = line.find_first_not_of(' ');
    if (indent > 3 || (line[indent] != '`' && line[indent] != '~'))
        return {};
    line.remove_prefix(indent);
    char ch = line.front();
    auto n = std::min(line.size(), line.find_first_not_of(ch));
    if (n < 3 || (ch == '`' && line.find('`', n) != Text::npos))
        return {};
    return {ch, n, trim(line.substr(n))};
}

inline Text heading(Text line, int &level) {
    auto indent = line.find_first_not_of(' ');
    if (indent > 3 || line[indent] != '#')
        return {};
    line.remove_prefix(indent);
    auto n = line.find_first_not_of('#');
    if (n > 6 || (line[n] != ' ' && line[n] != '\t'))
        return {};
    auto title = trim(line.substr(n));
    auto end = title.find_last_not_of('#');
    if (end != Text::npos && (title[end] == ' ' || title[end] == '\t'))
        title = trim(title.substr(0, end));
    if (!title.empty())
        level = int(n);
    return title;
}
} // namespace temper::local::markdown::syntax
