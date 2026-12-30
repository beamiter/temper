#include "excerpt.hpp"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <glib.h>
#include <stdexcept>
#include <string_view>

using namespace std;
namespace fs = std::filesystem;
namespace ex = temper::excerpt;
using ex::Collection;
using ex::Segment;

namespace {
void save(const fs::path &file, const string &text) {
    ofstream output(file, ios::binary);
    output << text;
    output.close();
    assert(output);
}

Segment lines(const string &file, int start, int end) {
    return ex::select(file, ex::read(file), start, end);
}

void reject(const Collection &items, char key, const Segment *part = nullptr, string_view reason = {}) {
    auto before = items;
    try {
        ex::apply(items, key, part);
        assert(false);
    } catch (const runtime_error &error) {
        assert(*error.what() && string_view(error.what()).find(reason) != string_view::npos);
        assert(items == before);
    }
}

void collect(Collection &items, const Segment &part) {
    auto next = ex::apply(items, 'a', &part);
    assert(!next.message.empty() && next.clipboard.empty());
    items = std::move(next.items);
}

void copies(const string &a, const string &b) {
    save(a, "  first\r\n\t中文\r\n\nlast");
    save(b, "other\n");
    auto current = lines(a, 1, 2), other = lines(b, 1, 1), blank = lines(a, 3, 3);
    assert(ex::apply({}, 'r', &current).clipboard == "  first\n\t中文");
    assert(ex::apply({}, 'y', &current).clipboard == ex::link(current));
    assert(ex::apply({}, 'x', &current).clipboard == ex::markdown(current));
    reject({}, 'r', &blank);
    Segment file{a, 0, 0, {}};
    assert(ex::apply({}, 'y', &file).clipboard == ex::link(file));
    for (char key : string("xra"))
        reject({}, key, &file);
    for (char key : string("xyra"))
        reject({}, key);

    Collection items;
    collect(items, current);
    collect(items, other);
    collect(items, current);
    assert(items == Collection({current, other}));
    auto checked = ex::apply(items, 'i');
    assert(checked.items == items && checked.clipboard.empty() && checked.message.find("2") != string::npos);
    assert(ex::apply(items, 'l').clipboard == ex::link(current) + "\n" + ex::link(other));
    assert(ex::apply(items, 'w').clipboard == ex::markdown(current) + "\n\n" + ex::markdown(other));
    save(a, "  newer\n\t中文\n\nlast");
    for (char key : string("xyra"))
        reject(items, key, &current);
    for (char key : string("ilw091"))
        reject(items, key, nullptr, "Excerpt 1");
    auto copy = ex::apply(items, '2');
    assert(copy.items == items && copy.clipboard == ex::anonymous(other, 2));
    reject(items, '3', nullptr, "Excerpt 3");
    auto updated = lines(a, 1, 2);
    collect(items, updated);
    assert(items == Collection({updated, other}));
    fs::remove(a);
    fs::create_symlink(b, a);
    reject({}, 'y', &file);
    reject(items, '1', nullptr, "Excerpt 1");
    auto dropped = ex::apply(items, 'g');
    assert(dropped.clipboard.empty() && dropped.items == Collection{other});
    assert(ex::apply(dropped.items, '1').clipboard == ex::anonymous(other, 1));
    fs::remove(a);
    auto cleared = ex::apply(items, 'z');
    assert(cleared.items.empty() && cleared.clipboard.empty());
    reject(cleared.items, 'l');
    reject(items, '?');
}

void merging(const string &a, const string &b) {
    string data;
    for (int i = 1; i <= 13; ++i)
        data += (i == 5 ? "" : to_string(i)) + "\n";
    save(a, data);
    save(b, data);
    Collection items;
    for (auto &part : {lines(a, 8, 10), lines(b, 4, 4), lines(a, 2, 2), lines(a, 10, 12), lines(a, 4, 6),
                       lines(a, 3, 3), lines(a, 5, 5), lines(b, 3, 3)})
        collect(items, part);
    auto ninth = lines(a, 7, 7);
    reject(items, 'a', &ninth);
    collect(items, items[4]);
    assert(items.size() == 8);
    auto low = lines(a, 2, 6), high = lines(a, 8, 12), second = lines(b, 3, 4);
    auto grouped = ex::apply(items, '0');
    assert(grouped.items == items && grouped.clipboard == ex::anonymous(low, 1) + "\n\n" +
                                                              ex::anonymous(high, 1) + "\n\n" +
                                                              ex::anonymous(second, 2));
    for (int i = 0; i < 8; ++i)
        assert(ex::apply(items, char('1' + i)).clipboard ==
               ex::anonymous(items[i], items[i].path == a ? 1 : 2));
    assert(grouped.clipboard.find(fs::path(a).parent_path().string()) == string::npos);
    auto merged = ex::apply(items, '9');
    assert(merged.clipboard.empty() && merged.items == Collection({high, second, low}));
    auto undo = ex::apply(merged.items, 'u');
    assert(undo.clipboard.empty() && undo.items == Collection({high, second}));
    save(a, "changed\n");
    fs::remove(b);
    auto prune = ex::apply(items, 'g');
    assert(prune.items.empty() && prune.clipboard.empty());
    assert(prune.message.find("Excerpt 1") != string::npos &&
           prune.message.find("Excerpt 8") != string::npos);

    data.clear();
    for (int i = 0; i < 257; ++i)
        data += "row\n";
    save(a, data);
    Collection too_many{lines(a, 1, 256), lines(a, 257, 257)};
    reject(too_many, '9', nullptr, "256");
    auto portable = ex::apply(too_many, '0');
    assert(portable.items == too_many && portable.clipboard.find("1-257") != string::npos);
}

void relocating(const string &a, const string &b) {
    save(a, "match\n\nend");
    save(b, "blank\n\t \nkeep");
    Collection items{lines(a, 1, 2), lines(b, 3, 3)};
    // A suffix of a longer line does not match. Neither does a terminal LF
    // standing in for a further empty line.
    save(a, "nomatch\n\nmatch\n\nmatch\n");
    save(b, "keep");
    auto moved = ex::apply(items, 'n');
    assert(moved.clipboard.empty() && moved.items == Collection({lines(a, 3, 4), lines(b, 1, 1)}));
    assert(ex::apply(moved.items, 'i').items == moved.items);
    save(b, "keep\nkeep");
    reject(items, 'n', nullptr, "Excerpt 2");
    assert(ex::apply(moved.items, 'n').items == moved.items); // Repeated but still at its saved lines.
    save(b, "missing");
    reject(items, 'n', nullptr, "Excerpt 2");
    save(b, "duplicate\n\t \nduplicate");
    Collection overlap{lines(b, 1, 1), lines(b, 3, 3)};
    auto whitespace = lines(b, 2, 2);
    save(b, "\t \nother\nduplicate");
    reject(overlap, 'n', nullptr, "Excerpt 2");
    reject({whitespace}, 'n', nullptr, "Excerpt 1");
    save(b, "old\nold");
    auto repeat = lines(b, 1, 2);
    save(b, "start\nold\nold\nold");
    reject({repeat}, 'n', nullptr, "Excerpt 1"); // Matches overlap.
}

void sizes(const string &path) {
    constexpr size_t cap = 64 * 1024;
    Segment empty{path, 1, 1, {}};
    auto room = cap - ex::markdown(empty).size();
    save(path, string(room, 'a'));
    Collection items;
    collect(items, lines(path, 1, 1));
    assert(ex::apply(items, 'w').clipboard.size() == cap);
    save(path, string(9, '\n') + items[0].text);
    reject(items, 'n', nullptr, "64 KiB"); // The new line numbers need more bytes.
    save(path, string(room + 1, 'a'));
    auto bigger = lines(path, 1, 1);
    reject(items, 'a', &bigger, "64 KiB");
    save(path, string(cap, 'x'));
    auto raw = lines(path, 1, 1);
    assert(ex::apply({}, 'r', &raw).clipboard.size() == cap);
    assert(ex::apply({}, 'x', &raw).clipboard.size() > cap);
    reject({}, 'a', &raw);
    auto second = Segment{path, 2, 2, "b"};
    auto first = Segment{path, 1, 1, string(room - ex::markdown(second).size() - 2, 'a')};
    save(path, first.text + "\nb");
    items.clear();
    collect(items, first);
    collect(items, second);
    assert(ex::apply(items, 'w').clipboard.size() == cap);
    second.text += "b";
    save(path, first.text + "\nbb");
    reject(items, 'a', &second, "Excerpt 2");
}

} // namespace

int main() {
    g_autofree char *tmp = g_dir_make_tmp("temper-excerpts-XXXXXX", nullptr);
    assert(tmp);
    fs::path root(tmp), one = root / "first", two = root / "second";
    fs::create_directories(one);
    fs::create_directories(two);
    auto a = (one / "demo.cpp").string(), b = (two / "demo.cpp").string();
    copies(a, b);
    merging(a, b);
    relocating(a, b);
    sizes(a);
    fs::remove_all(root);
}
