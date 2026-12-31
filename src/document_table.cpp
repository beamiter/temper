#include "preview_document.hpp"
#include <algorithm>
#include <stdexcept>
#include <tuple>
#include <vector>

namespace temper::local::document {
namespace {
using namespace std;
using Row = vector<string>;
constexpr unsigned row_count = 200, column_count = 16, max_pages = 10000;
constexpr size_t max_field = 131072, max_body = 176 * 1024;

// Keep one character beyond the widest display option to detect clipping.
// Newlines inside quoted cells must not split displayed rows.
string cell(string_view value, bool quoted) {
    string out;
    for (int n = 0; n < 49 && !value.empty(); ++n) {
        char c = value.front();
        size_t length = g_utf8_next_char(value.data()) - value.data();
        if (c == '\n')
            out += " ↵ ";
        else if (c == '\r' || c == '\t')
            out += ' ';
        else
            out.append(value.data(), length);
        value.remove_prefix(length);
        if (quoted && c == '"' && value.starts_with('"'))
            value.remove_prefix(1);
    }
    return out;
}

struct Reader {
    string_view text;
    char delimiter;

    // Consume a logical record, counting all fields but materializing only
    // the selected columns. Only delimiter detection permits a partial row.
    unsigned read(Row *out = nullptr, unsigned start = 0, bool strict = true) {
        size_t pos = 0;
        auto at = [&](char c) { return pos < text.size() && text[pos] == c; };
        auto end = [&] { return pos == text.size() || at('\r') || at('\n'); };
        unsigned columns = 0;
        while (columns || !end()) {
            bool quoted = at('"');
            if (quoted)
                ++pos;
            size_t begin = pos, doubled = 0;
            if (quoted) {
                for (;;) {
                    pos = text.find('"', pos);
                    if (pos == string_view::npos) {
                        if (strict)
                            throw runtime_error("Unclosed quote in table.");
                        pos = text.size();
                        break;
                    }
                    ++pos;
                    if (!at('"'))
                        break;
                    ++pos;
                    ++doubled;
                }
                if (strict && !end() && !at(delimiter))
                    throw runtime_error("Unexpected text after a quoted table field.");
            }
            while (!end() && !at(delimiter))
                ++pos;
            if (strict) {
                auto value = text.substr(begin, pos - begin - unsigned(quoted));
                if (value.size() > max_field &&
                    g_utf8_strlen(value.data(), value.size()) > glong(max_field + doubled))
                    throw runtime_error("A table field exceeds 131072 characters.");
                if (out && (!columns || (columns >= start && columns < start + column_count))) {
                    unsigned index = columns ? columns - start + (start != 0) : 0;
                    (*out)[index] = cell(value, quoted);
                }
            }
            if (++columns > max_pages * column_count)
                throw runtime_error("Too many table columns.");
            if (end())
                break;
            ++pos; // The delimiter starts another field, even at EOF.
        }
        if (at('\r'))
            ++pos;
        if (at('\n'))
            ++pos;
        text.remove_prefix(pos);
        return columns;
    }
};

char separator(string_view text) {
    // Score at most 32 logical records in the first 8192 characters. In a
    // tie, a later quoted field can distinguish decimals from delimiters.
    size_t bytes = 0;
    for (unsigned i = 0; i < 8192 && bytes < text.size(); ++i)
        bytes = g_utf8_next_char(text.data() + bytes) - text.data();
    size_t quotes[256]{};
    for (size_t i = 1; i < text.size(); ++i)
        if (text[i] == '"')
            ++quotes[static_cast<unsigned char>(text[i - 1])];
    char delimiter = ',';
    tuple<double, unsigned, size_t> best{};
    for (char candidate : {',', ';', '\t'}) {
        Reader sample{text.substr(0, bytes), candidate};
        unsigned width = 0, count = 0, matches = 0;
        for (int i = 0; i < 32 && !sample.text.empty(); ++i) {
            unsigned n = sample.read(nullptr, 0, false);
            if (n) {
                if (!count++)
                    width = n;
                matches += n == width;
            }
        }
        auto score = tuple{width > 1 ? double(matches) / count : 0., width > 1 ? width : 0u,
                           quotes[static_cast<unsigned char>(candidate)]};
        if (score > best) {
            best = score;
            delimiter = candidate;
        }
    }
    return delimiter;
}

unsigned width(const string &s) {
    unsigned cells = 0;
    for (auto *p = s.c_str(); *p; p = g_utf8_next_char(p))
        cells += g_unichar_iswide(g_utf8_get_char(p)) ? 2 : 1;
    return cells;
}

void format(Page &result, vector<Row> &rows) {
    result.table_rule_line = rows.size() > 1 ? 2 : 0;
    // ODS encodes empty rows as runs, including before the first cell.
    // They retain their line position without visible column separators.
    size_t columns = 0;
    for (auto &row : rows)
        columns = max(columns, row.size());
    // Shorten individual cells before a byte cap can hide entire records.
    for (int limit : {48, 32, 24, 16, 12, 8}) {
        vector<unsigned> widths(columns);
        for (auto &row : rows) {
            for (size_t i = 0; i < row.size(); ++i) {
                auto &s = row[i];
                if (g_utf8_strlen(s.data(), s.size()) > limit) {
                    s.resize(g_utf8_offset_to_pointer(s.data(), limit - 1) - s.data());
                    s += "…";
                    result.truncated = true;
                }
                widths[i] = max(widths[i], width(s));
            }
        }
        string &body = result.text;
        body.clear();
        for (size_t r = 0; r < rows.size(); ++r) {
            if (r == 1) {
                body += '\n';
                for (size_t i = 0; i < widths.size(); ++i) {
                    if (i)
                        body += "─┼─";
                    for (unsigned n = 0; n < widths[i]; ++n)
                        body += "─";
                }
            }
            if (r)
                body += '\n';
            for (size_t i = 0; i < rows[r].size(); ++i) {
                const auto &s = rows[r][i];
                if (i)
                    body += " │ ";
                body += s;
                body.append(widths[i] - width(s), ' ');
            }
            while (body.ends_with(' '))
                body.pop_back();
            if (body.size() > max_body)
                break;
        }
        if (body.size() <= max_body)
            return;
    }
    throw runtime_error("Table page too large.");
}
} // namespace

void format_rows(Page &result, vector<Row> &rows) {
    if (rows.empty())
        return;
    if (rows.size() > row_count + 1)
        throw runtime_error("Table page too large.");
    for (auto &row : rows) {
        if (row.size() > column_count + 1)
            throw runtime_error("Invalid table projection.");
        for (auto &field : row)
            field = cell(field, false);
    }
    format(result, rows);
}

Page table(string_view ext, string_view bytes, unsigned page) {
    if (ext != "csv" && ext != "tsv" && ext != "tab" && ext != "psv")
        throw runtime_error("Unsupported table format.");
    const string text = decode(bytes);
    if (text.find('\0') != string::npos)
        throw runtime_error("Table contains binary data.");
    char delimiter = ext == "csv" ? separator(text) : ext == "psv" ? '|' : '\t';

    // The last row can still change the number of column groups. Validate
    // the entire snapshot, bookmarking just the start of each 200-row block.
    Reader input{text, delimiter};
    unsigned columns = input.read(), count = 0;
    vector<string_view> blocks;
    while (!input.text.empty()) {
        if (count == max_pages * row_count)
            throw runtime_error("Too many table rows.");
        if (!(count % row_count))
            blocks.push_back(input.text);
        columns = max(columns, input.read());
        ++count;
    }
    unsigned groups = max(1u, (columns + column_count - 1) / column_count);
    auto pages = groups * max(size_t{1}, blocks.size());
    if (pages > max_pages)
        throw runtime_error("Too many table pages.");
    Page result;
    result.pages = pages;
    result.number = page && page <= pages ? page : 1;
    unsigned block = (result.number - 1) / groups;
    unsigned first = (result.number - 1) % groups * column_count;
    unsigned last = min(columns, first + column_count);
    unsigned offset = block * row_count, end = min(count, offset + row_count);
    for (char c : ext)
        result.label += g_ascii_toupper(c);
    if (count)
        result.label += " · " + to_string(offset + 1) + "–" + to_string(end) + " / " + to_string(count);
    if (groups > 1)
        result.label += " · cols " + to_string(first + 1) + "–" + to_string(last) + " / " +
                        to_string(columns) + (first ? " + col 1" : "");

    // The first column is additional to all 16 columns on continuation pages.
    vector<Row> rows(end - offset + 1, Row(last - first + (first != 0)));
    Reader{text, delimiter}.read(&rows.front(), first);
    if (count) {
        Reader body{blocks[block], delimiter};
        for (size_t i = 1; i < rows.size(); ++i)
            body.read(&rows[i], first);
    }
    format(result, rows);
    return result;
}
} // namespace temper::local::document
