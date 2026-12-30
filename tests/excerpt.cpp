#include "excerpt.hpp"
#include <cassert>
#include <climits>
#include <filesystem>
#include <fstream>
#include <glib.h>
#include <stdexcept>
#include <sys/stat.h>

namespace fs = std::filesystem;
using namespace std;
using namespace temper::excerpt;

static void rejects(auto attempt) {
    try {
        attempt();
        assert(false);
    } catch (const runtime_error &e) {
        assert(*e.what() && g_utf8_validate(e.what(), -1, nullptr));
    }
}

static void put(const string &path, const string &data) {
    ofstream out(path, ios::binary);
    out << data;
    out.close();
    assert(out);
}

int main() {
    string pattern = fs::temp_directory_path() / "temper-excerpt-XXXXXX";
    auto *tmp = g_mkdtemp(pattern.data());
    assert(tmp);
    fs::path root(tmp), directory = root / "source";
    fs::create_directory(directory);
    string path = directory / "中文 [a](b)#1%.CPP";
    put(path, "一\r\n\t二\r\n\r\nfour");
    auto snapshot = read(path);
    assert(snapshot == "一\n\t二\n\nfour");
    assert(select(path, snapshot, 2, 4).text == "\t二\n\nfour");
    assert(select(path, "abc\r\n\r\n", 1, 2).text == "abc\n");
    assert(select(path, "a\n\n", 2, 2).text.empty());
    assert(select(path, "\n", 1, 1).text.empty());
    rejects([&] { select(path, "", 1, 1); });
    rejects([&] { select(path, "a\n", 2, 2); });
    rejects([&] { select(path, snapshot, 0, 1); });
    rejects([&] { select(path, snapshot, 4, 3); });
    rejects([&] { select(path, snapshot, INT_MIN, INT_MAX); });
    rejects([&] { select(path, snapshot, INT_MAX, INT_MAX); });

    // select uses only the supplied source, even after a same-size edit or removal.
    put(path, "三\r\n\t二\r\n\r\nfour");
    assert(select(path, snapshot, 1, 1).text == "一");
    assert(select(path, read(path), 1, 1).text == "三");
    fs::remove(path);
    assert(select(path, snapshot, 1, 1).text == "一");
    rejects([&] { read(path); });

    Segment part{"/work/app.rs", 42, 45, "  a\nb\nc\nd"};
    const string ref = "[app.rs:42-45](/work/app.rs#L42-L45)";
    assert(link(part) == ref);
    assert(markdown(part) == ref + "\n\n```rust\n  a\nb\nc\nd\n```");
    assert(anonymous(part, 2) == "File 2 · app.rs:42-45\n\n```rust\n  a\nb\nc\nd\n```");
    assert(link({part.path, 0, 0, {}}) == "[app.rs](/work/app.rs)");
    assert(link({part.path, 5, 5, {}}) == "[app.rs:5](/work/app.rs#L5)");
    auto cpp = select(path, "code\n````\n``\nend", 1, 4);
    assert(link(cpp).starts_with(R"([中文 \[a\]\(b\)#1%.CPP:1-4])"));
    assert(link(cpp).ends_with("/中文%20%5Ba%5D%28b%29%231%25.CPP#L1-L4)"));
    assert(markdown(cpp).ends_with("\n\n`````cpp\ncode\n````\n``\nend\n`````"));
    assert(anonymous(cpp, 1).find(root.string()) == string::npos);
    assert(markdown({"/work/evil.<`img`>", 1, 1, "x"}).ends_with("\n\n```\nx\n```"));
    assert(link({"/work/x](malicious)[.rs", 1, 1, {}}) ==
           R"([x\]\(malicious\)\[.rs:1](/work/x%5D%28malicious%29%5B.rs#L1))");
    rejects([&] { anonymous(part, 0); });
    rejects([&] { markdown({path, 1, 2, "only one line"}); });
    rejects([&] { link({path, 0, 1, {}}); });
    rejects([&] { markdown({path, 0, 0, {}}); });
    for (string bad :
         {"relative", "/", "/./a", "/a/../b", "/a//b", "/a/", "/a/.", "/a\n", "/a\u202E", "/a\xff"}) {
        rejects([&] { link({bad, 0, 0, {}}); });
        rejects([&] { select(bad, "x", 1, 1); });
    }
    rejects([&] { link({"/a\0b"s, 1, 1, {}}); });
    for (string unsafe :
         {"\r", "\x1b[2J", "\x7f", "\u0085", "\u061c", "\u200b", "\u2028", "\u202e", "\ufeff"}) {
        string data = "ok\n" + unsafe;
        assert(select(path, data, 1, 1).text == "ok");
        rejects([&] { select(path, data, 2, 2); });
        rejects([&] { markdown({path, 1, 1, unsafe}); });
        rejects([&] { anonymous({path, 1, 1, unsafe}, 1); });
    }
    for (auto bad : {"x\0b"s, "x\xff"s, "x\r\r\n"s}) {
        put(path, bad);
        rejects([&] { read(path); });
        rejects([&] { select(path, bad, 1, 1); });
    }
    string file(1024 * 1024, 'f');
    put(path, file);
    assert(read(path) == file);
    put(path, file + '\n');
    rejects([&] { read(path); });
    rejects([&] { select(path, "x\n" + file, 1, 1); });
    string text = string(65533, 'x') + "中";
    assert(select(path, text + "\n", 1, 1).text == text);
    assert(markdown({path, 1, 1, text}).size() > text.size());
    rejects([&] { select(path, text + "!", 1, 1); });
    rejects([&] { markdown({path, 1, 1, text + "!"}); });
    string lines(257, '\n');
    assert(select(path, lines, 2, 257).text.size() == 255);
    rejects([&] { select(path, lines, 1, 257); });
    rejects([&] { markdown({path, 1, 257, string(256, '\n')}); });
    assert(!anonymous({path, 1, 257, string(256, '\n')}, 1).empty());
    rejects([&] { anonymous({path, 1, 2049, string(2048, '\n')}, 1); });

    put(path, "text\n");
    fs::create_symlink(path, root / "file-link");
    fs::create_directory_symlink(directory, root / "dir-link");
    int status = mkfifo((root / "pipe").c_str(), 0600);
    assert(status == 0);
    rejects([&] { read(directory.string()); });
    rejects([&] { read(root / "file-link"); });
    rejects([&] { read(root / "dir-link" / fs::path(path).filename()); });
    rejects([&] { read(root / "pipe"); });
    fs::remove_all(root);
}
