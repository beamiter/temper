#include "preview_document.hpp"

#include <cassert>
#include <climits>
#include <stdexcept>

using namespace temper::local::document;

namespace {
constexpr size_t limit = 180 * 1024;

std::string repeat(std::string_view text, size_t n) {
    std::string out;
    out.reserve(text.size() * n);
    while (n--)
        out += text;
    return out;
}

void rejects(std::string_view ext, std::string_view data, unsigned page = 1) {
    try {
        records(ext, data, page);
        assert(false);
    } catch (const std::runtime_error &e) {
        assert(std::string(e.what()).find("private") == std::string::npos);
    }
}

void encodings() {
    assert(decode("").empty());
    assert(decode("\xef\xbb\xbf雪\r\n") == "雪\r\n");
    assert(decode("\xff\xfe\x2d\x4e") == "中");
    assert(decode("\xfe\xff\x4e\x2d") == "中");
    assert(decode("\xfe\xff\xd8\x3c\xdf\x31") == "🌱");
    assert(decode("\xd6\xd0") == "中");
    assert(decode("\xff\xfe").empty());
    rejects("log", "\xfe\xff\x4e");
    rejects("log", "\xff\xfe\x01\xd8");
    rejects("srt", std::string("\xfe\xff\0\0", 4));
    rejects("jsonl", std::string("12\0", 3));
    rejects("log", "\xd6\xd0\x81");
    auto data = "\"\xc3\xa9\"\r\n" + repeat("0\n", 99) + "\"\xd6\xd0\"";
    auto first = records("jsonl", data, 1);
    assert(first.pages == 2 && first.text.starts_with("[\n  \"茅\""));
    rejects("ndjson", data + "\xff");
}

void logs() {
    auto empty = records("log", "", 0);
    assert(empty.number == 1 && empty.pages == 1 && empty.text.empty() && empty.label == "LOG");
    const auto rows = repeat("a\rb\nc\r\n", 100);
    for (auto ext : {"log", "srt", "vtt", "lrc"}) {
        auto first = records(ext, rows + "尾\r", UINT_MAX);
        assert(first.pages == 2 && first.number == 1 && first.label.ends_with(" · 1–300 / 301"));
        assert(first.text == repeat("a\nb\nc\n", 100));
        auto last = records(ext, rows + "尾\r", 2);
        assert(last.text == "尾\n" && last.label.ends_with(" · 301–301 / 301"));
        assert(records(ext, rows, 2).pages == 1);
    }
    auto prefix = std::string(limit - 1, 'x');
    auto cut = records("srt", rows + prefix + "雪", 2);
    assert(cut.truncated && cut.text == prefix);
    assert(!records("srt", prefix + "\r\n", 1).truncated);
    rejects("vtt", rows + '\0', 4);
    rejects("vtt", std::string(3000001, '\n'));
    rejects("log", std::string(16 * 1024 * 1024 + 1, 'x'));
}

void streams() {
    auto head = repeat("  1\r\n\u2003\n", 99) + std::string(150000, ' ') + "\"雪\u2028\"\r\n";
    auto data = head + "\n\t\n  {\"id\":101}\r\n";
    auto first = records("jsonl", data, 1);
    assert(first.label == "JSONL · 1–100 / 101" && first.text.ends_with("\"雪\u2028\"\n]"));
    auto last = records("ndjson", data, 2);
    assert(last.number == 2 && last.pages == 2 && last.label == "NDJSON · 101–101 / 101");
    assert(last.text == "[\n  {\n    \"id\": 101\n  }\n]");
    auto bad = records("ndjson", data + "  \n{unfinished", 2);
    assert(bad.label == "NDJSON · 101–102 / 102 · unformatted");
    assert(bad.text == "  {\"id\":101}\n{unfinished");
    assert(records("jsonl", "\r\n\t \n", 1).text == "[]");
    auto million = repeat("0\n", 1000000);
    auto tail = records("jsonl", million + "\n \t", 10000);
    assert(tail.pages == 10000 && tail.number == 10000 &&
           tail.text == "[" + repeat("\n  0,", 99) + "\n  0\n]");
    rejects("jsonl", million + "0");
}

void formatted() {
    auto data = R"({"a":[true,false,null,-1.5e+3],"\u96ea":"\ud83c\udf31","b":{}})";
    auto result = records("json", data, 7);
    assert(result.label == "JSON" && result.number == 1 && !result.truncated);
    assert(result.text == "{\n  \"a\": [\n    true,\n    false,\n    null,\n    -1.5e+3\n  ],\n  \"雪\": "
                          "\"🌱\",\n  \"b\": {}\n}");
    for (auto malformed : {"[0,]", "01", "1e", "{\"key\": }", "true 2", R"("\q")", R"("\ud800")"}) {
        auto bad = records("json", malformed, 1);
        assert(bad.label == "Source · unformatted" && bad.text == malformed);
    }
    auto deep = std::string(128, '[') + repeat("0,", 1100000) + "0" + std::string(128, ']');
    auto huge = records("json", deep, 1);
    assert(huge.label == "JSON" && huge.truncated && huge.text.size() == limit);
    assert(huge.text.starts_with("[\n  [\n    ["));
    for (auto ext : {"json", "ndjson"}) {
        auto bad = records(ext, deep + "\n{unfinished", 1);
        assert(bad.truncated && bad.label.ends_with("unformatted") && bad.text == deep.substr(0, limit));
    }
    rejects("json", std::string(4 * 1024 * 1024 + 1, '0'));
}

void notebooks() {
    std::string cell = R"cell({"cell_type":"code","source":"print(1)","outputs":["private"]})cell";
    auto head = "{\"cells\":[" + repeat(cell + ",", 20);
    auto data = head + R"({"cell_type":"markdown","source":["A\r","\n雪"],"attachments":["private"]}]})";
    auto first = records("ipynb", data, 3);
    assert(first.pages == 2 && first.number == 1 &&
           first.text == repeat("[code]\nprint(1)\n\n", 19) + "[code]\nprint(1)");
    auto last = records("ipynb", data, 2);
    assert(last.label == "Notebook · source cells · 21–21 / 21" && last.text == "[markdown]\nA\n雪");
    assert(records("ipynb", R"({"cells":[]})", 1).text.empty());
    for (auto page : {1, 3}) {
        rejects("ipynb", head + R"({"cell_type":"code","outputs":["private"]}]})", page);
        rejects("ipynb", head + R"({"cell_type":"code","source":["private",null]}]})", page);
        rejects("ipynb", head + R"({"cell_type":"code","source":"a","source":"private"}]})", page);
        rejects("ipynb", head + R"({"cell_type":"code","source":"a\u0000private"}]})", page);
        rejects("ipynb", R"({"cells":"private"})", page);
    }
}
} // namespace

int main() {
    encodings();
    logs();
    streams();
    formatted();
    notebooks();
    rejects("unsupported", "private");
}
