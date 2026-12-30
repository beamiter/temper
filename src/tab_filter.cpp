#include "tab_filter.hpp"

#include <cstdint>
#include <cwchar>
#include <cwctype>
#include <locale.h>

namespace temper {
namespace {

using Text = std::wstring_view;

// Use an explicit UTF-8 locale for Unicode titles even before GTK initializes.
// The scope is thread-local and never changes the process's locale.
class Utf8Scope {
    locale_t previous_;

  public:
    Utf8Scope() {
        static locale_t utf8 = newlocale(LC_CTYPE_MASK, "C.UTF-8", nullptr);
        previous_ = uselocale(utf8);
    }
    ~Utf8Scope() { uselocale(previous_); }
};

bool decode(std::string_view bytes, std::wstring &out, bool query) {
    std::mbstate_t state{};
    while (!bytes.empty()) {
        wchar_t c;
        const auto used = std::mbrtowc(&c, bytes.data(), bytes.size(), &state);
        if (used == 0 || used > bytes.size() || c > 0x10ffff)
            return false;
        if (query && ((c < 32 || (c >= 127 && c <= 159)) || c == 0xfffd || (c >= 0x202a && c <= 0x202e) ||
                      (c >= 0x2066 && c <= 0x2069)))
            return false;
        out.push_back(std::towlower(c));
        bytes.remove_prefix(used);
    }
    return true;
}

constexpr Text spaces = L" \u00a0\u1680\u2000\u2001\u2002\u2003\u2004\u2005\u2006\u2007\u2008\u2009\u200a"
                        L"\u2028\u2029\u202f\u205f\u3000";

Text trim(Text s) {
    const auto start = s.find_first_not_of(spaces);
    if (start == Text::npos)
        return {};
    return s.substr(start, s.find_last_not_of(spaces) - start + 1);
}

bool number(Text s, uint32_t &result) {
    result = 0;
    for (auto c : s) {
        if (c < L'0' || c > L'9')
            return false;
        auto digit = static_cast<uint32_t>(c - L'0');
        if (result > (UINT32_MAX - digit) / 10)
            return false;
        result = result * 10 + digit;
    }
    return result != 0;
}

bool pane_range(Text value, uint32_t &low, uint32_t &high) {
    if (value.ends_with(L'+')) {
        high = UINT32_MAX;
        return number(value.substr(0, value.size() - 1), low);
    }
    if (auto dash = value.find(L'-'); dash != Text::npos)
        return number(value.substr(0, dash), low) && number(value.substr(dash + 1), high) && low <= high;
    if (!number(value, low))
        return false;
    high = low;
    return true;
}

} // namespace

bool match_tab(const TabInfo &tab, std::string_view query, bool ignore_current) {
    if (query.empty())
        return true;
    if (query.size() > 4096)
        return false;
    Utf8Scope locale;
    std::wstring folded;
    if (!decode(query, folded, true))
        return false;

    Text rest = trim(folded);
    bool require_active = false, exclude_active = false;
    while (!rest.empty()) {
        const Text token = rest.substr(0, rest.find_first_of(spaces));
        const auto colon = token.find_first_of(L":：");
        if (colon == Text::npos)
            break;
        Text key = token.substr(0, colon);
        const Text value = token.substr(colon + 1);
        if (key == L"title" || key == L"标题") {
            rest = trim(rest.substr(colon + 1));
            if (rest.empty())
                return false;
            break;
        }
        const bool exclude = key.starts_with(L'-');
        if (exclude)
            key.remove_prefix(1);
        bool matches;
        if (key == L"panes" || key == L"窗格数") {
            uint32_t low, high;
            if (tab.panes < 1 || !pane_range(value, low, high))
                return false;
            const auto count = static_cast<uint32_t>(tab.panes);
            matches = low <= count && count <= high;
        } else if (key == L"is" || key == L"状态") {
            if (value == L"pinned" || value == L"置顶")
                matches = tab.pinned;
            else if (value == L"marked" || value == L"标记")
                matches = tab.marked;
            else if (value == L"private" || value == L"私密" || value == L"隐藏标题")
                matches = tab.private_title;
            else if (value == L"split" || value == L"分屏") {
                if (tab.panes < 1)
                    return false;
                matches = tab.split || tab.panes > 1;
            } else if (value == L"active" || value == L"current" || value == L"当前") {
                (exclude ? exclude_active : require_active) = true;
                if (require_active && exclude_active)
                    return false;
                matches = ignore_current ? !exclude : tab.active;
            } else
                return false;
        } else
            break; // Unknown prefixes such as ssh:host are regular title text.
        if (matches == exclude)
            return false;
        rest = trim(rest.substr(token.size()));
    }
    if (rest.empty())
        return true;
    if (tab.private_title)
        return Text(L"private").find(rest) != Text::npos;
    std::wstring title;
    return decode(tab.title, title, false) && title.find(rest) != Text::npos;
}

} // namespace temper
