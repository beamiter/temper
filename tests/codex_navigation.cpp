#include "codex_navigation.hpp"
#include <algorithm>
#include <cassert>
#include <utility>

using namespace temper::codex;
using namespace std;

namespace {
constexpr auto none = Navigation::none;
using Rows = vector<size_t>;

Conversation sample() {
    return {{"thread", "Example"},
            {{"ask", "one", "user", "Check src/a.cpp:10:3", {}, ""},
             {"z", "one", "change", "older", {"src/a.cpp"}, "completed", true},
             {"a", "one", "change", "+ docs/patch.md", {"src/a.cpp", "src/b.cpp"}, "completed", true},
             {"note", "two", "assistant", "See src/a.cpp:30-33 and src/c.cpp:5", {}, ""},
             {"d", "two", "change", "+ src/a.cpp", {"src/d.cpp"}, "failed"}}};
}

bool load(Navigation &nav, Conversation chat) {
    auto index = index_files("/fixture", chat.messages);
    return nav.replace(std::move(chat), std::move(index));
}

size_t file(const Navigation &nav, const string &path) {
    const auto &files = nav.index.files;
    auto it = ranges::find(files, path, &File::path);
    assert(it != files.end());
    return size_t(it - files.begin());
}

void references() {
    Navigation n;
    assert(load(n, {}) && n.file == none && n.message == none);
    assert(!n.follow() && !n.move(1) && n.related(0).empty());
    assert(!n.toggle_review(0) && n.next_pending(none) == none && n.checklist().empty());
    assert(load(n, sample()) && n.file == 0 && n.message == 4);
    auto a = file(n, "src/a.cpp"), b = file(n, "src/b.cpp");
    assert(n.index.files.size() == 4 && n.changed[a] == 2 && n.latest[a] == 3);
    assert(n.position(a) == 3 && (n.related(2) == Rows{a, b}));
    n.open_from_message(a); // A patch mention alone cannot create a link.
    n.select(a, 4);
    n.select(none);
    assert(n.file == 0 && n.message == 4);
    n.select(a);
    assert(n.message == 3 && n.current().line == 30 && n.current().last == 33);
    assert(!n.move(1) && !n.move(0) && n.move(-1) && n.message == 2);
    n.open_from_message(b);
    assert(n.file == b && n.choices[b] == 0 && n.message == 2);
    n.select(a);
    assert(n.position(a) == 2 && n.move(-1) && n.move(-1) && !n.move(-1));
    assert(n.message == 0 && n.current().line == 10 && n.current().column == 3);

    auto next = sample();
    next.messages.push_back({"more", "two", "user", "src/a.cpp:100", {}, ""});
    assert(load(n, next) && n.file == file(n, "src/a.cpp") && n.current().line == 10);
    assert(n.follow() && !n.choices[n.file] && n.current().line == 100 && n.message == 5);
}

void lost_selection() {
    Navigation n;
    auto chat = sample();
    assert(load(n, chat));
    n.select(file(n, "src/c.cpp"), 0);
    n.select(file(n, "src/a.cpp"), 0);
    chat.messages[3].text = "See src/a.cpp:30-33";
    assert(!load(n, chat) && n.current().line == 10); // Nonselected pin disappeared.
    chat.messages[0].text = "Check src/a.cpp:10:4";
    assert(!load(n, chat) && !n.choices[n.file] && n.current().line == 30);
    n.message = 4;
    chat.messages.pop_back();
    assert(!load(n, chat) && n.message == 3 && n.current().line == 30);
    assert(load(n, chat));
    n.select(file(n, "src/b.cpp"));
    chat.messages[2].paths.pop_back();
    assert(!load(n, chat) && n.file == 0);
}

void pending() {
    Navigation n;
    assert(load(n, sample()));
    auto a = file(n, "src/a.cpp"), b = file(n, "src/b.cpp");
    auto c = file(n, "src/c.cpp"), d = file(n, "src/d.cpp");
    assert((n.filter(true, "", false, true) == Rows{d, c, a}));
    assert((n.filter(true, "", true, false) == Rows{d, a, b}));
    assert(n.filter(true, "", true, true) == Rows{d});
    assert(n.filter(true, "", false, true, true) == Rows{d});
    assert(n.filter(true, "SRC/A", false, false, true) == Rows{a});
    assert((n.filter(false, "", true, false, true) == Rows{1, 2, 4}));
    assert(n.filter(false, "sEE", false, true, true) == Rows{3});
    assert(!n.toggle_review(c) && !n.toggle_review(none));
    n.select(a, 0);
    assert(n.next_pending(none) == d && n.next_pending(d) == a && n.next_pending(b) == d);
    assert(n.toggle_review(a) && n.reviewed[a] && n.next_pending(d) == b);
    assert((n.filter(true, "", false, false, true) == Rows{d, b}));
    assert(n.toggle_review(b) && n.next_pending(d) == none && n.next_pending(a) == d);
    assert(n.toggle_review(d) && n.next_pending(none) == none);
    assert(n.toggle_review(a) && !n.reviewed[a] && n.next_pending(b) == a);
    assert(n.file == a && n.message == 0 && n.choices[a] == 0);
}

void refresh() {
    Navigation n;
    auto chat = sample();
    assert(load(n, chat));
    assert(n.toggle_review(file(n, "src/a.cpp")) && n.toggle_review(file(n, "src/d.cpp")));
    chat.messages.push_back({"msg", "three", "assistant", "src/b.cpp and src/a.cpp:7", {}, ""});
    assert(load(n, chat) && n.reviewed[file(n, "src/a.cpp")] && !n.reviewed[file(n, "src/d.cpp")]);
    assert(n.toggle_review(file(n, "src/b.cpp")));
    chat.messages.push_back({"new", "three", "change", "later", {"src/a.cpp"}, "completed", true});
    assert(load(n, chat) && !n.reviewed[file(n, "src/a.cpp")] && n.reviewed[file(n, "src/b.cpp")]);
    chat.messages.pop_back();
    assert(load(n, chat) && !n.reviewed[file(n, "src/a.cpp")]); // No resurrection.
    chat.thread.id = "other";
    assert(load(n, chat) && !n.reviewed[file(n, "src/b.cpp")]);

    // A multi-file change shares one version, but its marks are independent.
    auto invalidates = [&](auto mutate) {
        auto next = sample();
        assert(load(n, next));
        assert(n.toggle_review(file(n, "src/a.cpp")) && n.toggle_review(file(n, "src/b.cpp")));
        mutate(next.messages[2]);
        assert(load(n, next));
        assert(!n.reviewed[file(n, "src/a.cpp")] && !n.reviewed[file(n, "src/b.cpp")]);
    };
    invalidates([](Message &m) { m.id += "x"; });
    invalidates([](Message &m) { m.turn += "x"; });
    invalidates([](Message &m) { m.status = "failed"; });
    invalidates([](Message &m) { m.text += "\n+new line"; });
    invalidates([](Message &m) { ranges::reverse(m.paths); });
    invalidates([](Message &m) { m.complete = false; });
    assert(n.toggle_review(file(n, "src/b.cpp"))); // Incomplete old evidence cannot carry either.
    assert(load(n, sample()) && !n.reviewed[file(n, "src/b.cpp")]);
}

void markdown() {
    Navigation n;
    Conversation chat{{"id", ""}, {{"msg", "t", "user", "docs/readme.md:10", {}, ""}}};
    assert(load(n, chat) && n.checklist().empty());
    chat.messages.push_back(
        {"edit", "t", "change", "private patch", {"路径/`a``.md", "src/main.c"}, "failed"});
    assert(load(n, chat) && n.toggle_review(file(n, "src/main.c")));
    assert(n.checklist() == "### Review checklist · 1/2 reviewed\n\n"
                            "- [x] `src/main.c`\n- [ ] ``` 路径/`a``.md ```");
}
} // namespace

int main() {
    references();
    lost_selection();
    pending();
    refresh();
    markdown();
}
