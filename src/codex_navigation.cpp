#include "codex_navigation.hpp"
#include "file_access.hpp"
#include <algorithm>
#include <unordered_map>

namespace temper::codex {
using namespace std;
namespace {
bool same_item(const Message &a, const Message &b) {
    return !a.turn.empty() && !a.id.empty() && a.turn == b.turn && a.id == b.id && a.role == b.role;
}
bool same_change(const Message &a, const Message &b) {
    return a.complete && b.complete && same_item(a, b) && a.status == b.status && a.text == b.text &&
           a.paths == b.paths;
}
auto reference(const File &f, size_t message) {
    return ranges::lower_bound(f.mentions, message, {}, &Mention::message);
}
string code_span(const string &path) {
    // The index rejects line breaks and controls. Use a delimiter longer
    // than any backtick run, with padding to preserve literal edge ticks.
    size_t run = 0, longest = 0;
    for (char c : path) {
        run = c == '`' ? run + 1 : 0;
        longest = max(longest, run);
    }
    string delimiter(longest + 1, '`');
    const char *pad = longest || path.starts_with(' ') || path.ends_with(' ') ? " " : "";
    return delimiter + pad + path + pad + delimiter;
}
} // namespace

bool Navigation::replace(Conversation next, Index next_index) {
    Navigation view;
    view.chat = std::move(next);
    view.index = std::move(next_index);
    const auto &files = view.index.files;
    const auto &messages = view.chat.messages;
    view.choices.resize(files.size());
    view.latest.resize(files.size(), none);
    view.changed.resize(files.size(), none);
    view.reviewed.resize(files.size());
    const bool refresh = !chat.thread.id.empty() && chat.thread.id == view.chat.thread.id;
    unordered_map<string, size_t> previous;
    if (refresh)
        for (size_t i = 0; i < index.files.size(); ++i)
            previous.emplace(index.files[i].path, i);
    bool lost = false;
    for (size_t i = 0; i < files.size(); ++i) {
        const auto &f = files[i];
        for (const auto &m : f.mentions) {
            // index_files uses only explicit paths for changes, never diff
            // text. Mentions are chronological regardless of item IDs.
            if (messages[m.message].role == "change")
                view.changed[i] = m.message;
            if (messages[m.message].turn == messages.back().turn)
                view.latest[i] = m.message;
        }
        auto it = previous.find(f.path);
        if (it == previous.end())
            continue;
        auto old = it->second;
        previous.erase(it);
        if (old == file)
            view.file = i;
        if (reviewed[old] && changed[old] != none && view.changed[i] != none)
            view.reviewed[i] = same_change(chat.messages[changed[old]], messages[view.changed[i]]);
        if (!choices[old])
            continue;
        const auto &pin = index.files[old].mentions[*choices[old]];
        for (size_t j = 0; j < f.mentions.size(); ++j) {
            const auto &m = f.mentions[j];
            if (same_item(chat.messages[pin.message], messages[m.message]) && m.line == pin.line &&
                m.column == pin.column && m.last == pin.last) {
                view.choices[i] = j;
                break;
            }
        }
        lost |= !view.choices[i];
    }
    lost |= ranges::any_of(previous, [&](const auto &entry) { return choices[entry.second].has_value(); });
    if (refresh && file != none && view.file == none)
        lost = true;
    if (view.file == none && !files.empty())
        view.file = 0;
    if (refresh && message != none) {
        for (size_t i = 0; i < messages.size(); ++i) {
            if (same_item(chat.messages[message], messages[i])) {
                view.message = i;
                break;
            }
        }
        lost |= view.message == none;
    }
    if (view.message == none && !messages.empty())
        view.message = messages.size() - 1;
    *this = std::move(view);
    return !lost;
}

size_t Navigation::position(size_t i) const {
    return choices.at(i).value_or(index.files.at(i).mentions.size() - 1);
}
const Mention &Navigation::current() const {
    return index.files.at(file).mentions.at(position(file));
}
void Navigation::select(size_t i, optional<size_t> pin) {
    if (i >= index.files.size() || (pin && *pin >= index.files[i].mentions.size()))
        return;
    file = i;
    if (pin)
        choices[file] = pin;
    message = current().message;
}
bool Navigation::follow() {
    if (file == none)
        return false;
    choices[file].reset();
    select(file);
    return true;
}
bool Navigation::move(int direction) {
    if (file == none)
        return false;
    size_t i = position(file);
    if ((direction < 0 && !i) || (direction > 0 && i + 1 >= index.files[file].mentions.size()) || !direction)
        return false;
    select(file, direction < 0 ? i - 1 : i + 1);
    return true;
}
vector<size_t> Navigation::related(size_t item) const {
    vector<size_t> rows;
    for (size_t i = 0; i < index.files.size(); ++i) {
        const auto &f = index.files[i];
        auto it = reference(f, item);
        if (it != f.mentions.end() && it->message == item)
            rows.push_back(i);
    }
    return rows;
}
void Navigation::open_from_message(size_t i) {
    if (i >= index.files.size())
        return;
    const auto &f = index.files[i];
    auto it = reference(f, message);
    if (it != f.mentions.end() && it->message == message)
        select(i, size_t(it - f.mentions.begin()));
}
bool Navigation::toggle_review(size_t i) {
    if (i >= changed.size() || changed[i] == none)
        return false;
    reviewed[i].flip();
    return true;
}
size_t Navigation::next_pending(size_t from) const {
    const auto n = changed.size();
    if (from != none && from >= n)
        return none;
    for (size_t step = from == none ? 0 : 1; step < n; ++step) {
        auto i = from == none ? step : (from + step) % n;
        if (changed[i] != none && !reviewed[i])
            return i;
    }
    return none;
}
string Navigation::checklist() const {
    string rows;
    size_t marked = 0, total = 0;
    for (size_t i = 0; i < changed.size(); ++i) {
        if (changed[i] == none)
            continue;
        ++total;
        marked += reviewed[i];
        rows += reviewed[i] ? "\n- [x] " : "\n- [ ] ";
        rows += code_span(index.files[i].path);
    }
    if (!total)
        return {};
    return "### Review checklist · " + to_string(marked) + "/" + to_string(total) + " reviewed\n" + rows;
}
vector<size_t> Navigation::filter(bool files, const string &text, bool changes_only, bool last_turn,
                                  bool pending) const {
    vector<size_t> result;
    const string query = local::fold(text);
    auto matches = [&](const string &s) {
        return query.empty() || local::fold(s).find(query) != string::npos;
    };
    const auto &rows = chat.messages;
    if (files) {
        const bool need_change = changes_only || pending;
        for (size_t i = 0; i < index.files.size(); ++i) {
            if ((need_change && changed[i] == none) || (pending && reviewed[i]))
                continue;
            if (last_turn &&
                (latest[i] == none || (need_change && rows[changed[i]].turn != rows.back().turn)))
                continue;
            if (matches(index.files[i].path))
                result.push_back(i);
        }
    } else {
        for (size_t i = 0; i < rows.size(); ++i) {
            const auto &m = rows[i];
            if ((!changes_only || m.role == "change") && (!last_turn || m.turn == rows.back().turn) &&
                matches(m.text))
                result.push_back(i);
        }
    }
    return result;
}
} // namespace temper::codex
