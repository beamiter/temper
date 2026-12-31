#include "preview_document.hpp"
#include <algorithm>
#include <cassert>
#include <stdexcept>

using namespace std;
using temper::local::document::table;
namespace {
void reject(string_view source, unsigned page = 1, string_view ext = "csv") {
    try {
        (void)table(ext, source, page);
        assert(false);
    } catch (const runtime_error &error) {
        assert(string_view(error.what()).find("PRIVATE") == string_view::npos);
    }
}

void formats() {
    auto empty = table("csv", "", 7);
    assert(empty.label == "CSV" && empty.text.empty() && empty.pages == 1 && empty.number == 1);
    auto header = table("tsv", "name\tport\n", 1);
    assert(header.label == "TSV" && header.text == "name │ port" && !header.image && !header.truncated);
    auto data = table("csv", "\xef\xbb\xbfID,Name\r\n1,海湾\r\n22,A\n3,⛵", 1);
    assert(data.label == "CSV · 1–3 / 3");
    assert(data.text == "ID │ Name\n───┼─────\n1  │ 海湾\n22 │ A\n3  │ ⛵");
    auto wide = table("tab", "港口\t时间\nA\t07:30\n青岛\t07:45", 1);
    assert(wide.text == "港口 │ 时间\n─────┼──────\nA    │ 07:30\n青岛 │ 07:45");

    const auto city = table("psv", "城市|列\n上海|青岛", 1);
    assert(city.label == "PSV · 1–1 / 1");
    for (auto bytes : {"\xb3\xc7\xca\xd0|\xc1\xd0\n\xc9\xcf\xba\xa3|\xc7\xe0\xb5\xba"sv,
                       "\xff\xfe\xceW\x02^|\0\x17R\n\0\nNwm|\0R\x97\x9b\x5c"sv,
                       "\xfe\xffW\xce^\x02\0|R\x17\0\nN\nmw\0|\x97R\x5c\x9b"sv})
        assert(table("psv", bytes, 1).text == city.text);

    auto ragged = table("csv", "a,b,\r1\r\r2,,3\r", 1);
    assert(ragged.text == "a │ b │\n──┼───┼──\n1 │   │\n  │   │\n2 │   │ 3");
    assert(table("csv", "value\n=1+1\n<b>", 1).text == "value\n─────\n=1+1\n<b>");
}

void quotes() {
    auto t = table("csv", "id;cost;text\n1;2,30;\"open; \"\"west\"\"\nnow\"\n2;3,40;\"end\"", 1);
    assert(t.label == "CSV · 1–2 / 2");
    assert(t.text.find("1  │ 2,30 │ open; \"west\" ↵ now") != string::npos);
    auto tab = table("csv", "A\tB\n1\t\"a\tb\r\nc\"\n", 1);
    assert(tab.text.ends_with("1 │ a b  ↵ c"));
    assert(table("psv", "A|B\n1|\"a|b\"", 1).text.ends_with("1 │ a|b"));
    assert(table("csv", "A,B\n1,a\"b", 1).text.ends_with("1 │ a\"b"));
    // The opening quote that resolves the comma/semicolon tie is outside the sample.
    string amb = "X,Y;Z\n";
    for (int i = 0; i < 1500; ++i)
        amb += "2,55;5\n";
    amb += "3,10;\"ok\"";
    auto last = table("csv", amb, 8);
    assert(last.text.ends_with("3,10 │ ok"));
}

void pages() {
    string input;
    for (int row = 0; row <= 201; ++row) {
        input += row ? "row-" + to_string(row) : "key";
        for (int col = 2; col <= 33; ++col)
            input += "," + to_string(row) + ":" + to_string(col);
        input += "\n";
    }
    auto first = table("csv", input, 1);
    assert(first.pages == 6 && first.label == "CSV · 1–200 / 201 · cols 1–16 / 33");
    assert(first.text.ends_with("200:16") && first.text.find("0:17") == string::npos);
    assert(table("csv", input, 0).text == first.text);
    assert(table("csv", input, 7).text == first.text);
    auto second = table("csv", input, 2);
    assert(second.number == 2 && second.label == "CSV · 1–200 / 201 · cols 17–32 / 33 + col 1");
    assert(second.text.starts_with("key     │ 0:17") && second.text.ends_with("200:32"));
    assert(second.text.find("row-200 │ 200:17") != string::npos);
    auto tail = table("csv", input, 6);
    assert(tail.label == "CSV · 201–201 / 201 · cols 33–33 / 33 + col 1");
    assert(tail.text.starts_with("key     │ 0:33") && tail.text.ends_with("row-201 │ 201:33"));

    // The final record alone makes an extra column group. Newlines inside
    // quotes and a blank record both count as part of a single logical record.
    string uneven = "id,name\n\n";
    for (int i = 0; i < 199; ++i)
        uneven += "1,\"a\nb\"\n";
    uneven += "end" + string(16, ',') + "last";
    auto late = table("csv", uneven, 4);
    assert(late.pages == 4 && late.text.ends_with("end │ last"));
    assert(late.label == "CSV · 201–201 / 201 · cols 17–17 / 17 + col 1");
    reject(uneven + "\nPRIVATE,\"truncated", 1);
    reject(uneven + "\nPRIVATE,\"truncated", 99);
}

void limits() {
    assert(!table("csv", string(48, 'x'), 1).truncated);
    auto cut = table("csv", string(49, 'x'), 1);
    assert(cut.truncated && cut.text == string(47, 'x') + "…");
    string glyphs;
    for (int i = 0; i < 48; ++i)
        glyphs += "🌅";
    string data;
    for (int i = 0; i <= 200; ++i) {
        data += to_string(i);
        for (int j = 1; j <= 32; ++j)
            data += "," + glyphs;
        data += "\n";
    }
    auto dense = table("csv", data, 2);
    assert(dense.truncated && dense.text.size() <= 176 * 1024);
    assert(g_utf8_validate(dense.text.data(), dense.text.size(), nullptr));
    assert(count(dense.text.begin(), dense.text.end(), '\n') == 201);
    assert(dense.text.find("\n200 │ ") != string::npos);
    reject("a,b\n1,\"PRIVATE\"extra\n");
    reject("a,b\n1,PRIVATE\0xyz"sv);
    reject("\xff\xfe\x41\0\0\0"sv);
    reject("\xff\xfe\x41"sv);
    reject("\xff");
    reject("PRIVATE", 1, "txt");
    reject(string(131073, 'x'));
    reject(string(160000, ','));
    reject(string(2000002, '\n'));
    reject(string(200000, '\n') + string(160, ',')); // Combined pages, not just each axis.
    auto maximum = table("csv", string(159999, ',') + "last", 10000);
    assert(maximum.pages == 10000 && maximum.text.ends_with("last"));
}
} // namespace

int main() {
    formats();
    quotes();
    pages();
    limits();
}
