#include "phone_screen.hpp"
#include <cassert>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

using namespace std;
using namespace temper;

namespace {
// A private, synthetic screen. No PTY or child process.
struct Fixture {
    GtkWindow *window = GTK_WINDOW(gtk_window_new());
    VteTerminal *vte = VTE_TERMINAL(vte_terminal_new());

    Fixture(int cols, int rows) {
        vte_terminal_set_size(vte, cols, rows);
        // Keep the virtual terminal's natural size even on a small Xvfb screen.
        int width, height;
        gtk_widget_measure(GTK_WIDGET(vte), GTK_ORIENTATION_HORIZONTAL, -1, nullptr, &width, nullptr,
                           nullptr);
        gtk_widget_measure(GTK_WIDGET(vte), GTK_ORIENTATION_VERTICAL, width, nullptr, &height, nullptr,
                           nullptr);
        gtk_widget_set_size_request(GTK_WIDGET(vte), width, height);
        auto *fixed = gtk_fixed_new();
        gtk_fixed_put(GTK_FIXED(fixed), GTK_WIDGET(vte), 0, 0);
        auto *scroll = gtk_scrolled_window_new();
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), fixed);
        gtk_window_set_child(window, scroll);
        gtk_window_set_default_size(window, 320, 128);
        gtk_window_present(window);
    }
    ~Fixture() { gtk_window_destroy(window); }
    void write(const string &output, string_view marker) {
        vte_terminal_feed(vte, output.data(), output.size());
        auto until = g_get_monotonic_time() + 3000000;
        while (g_get_monotonic_time() < until) {
            g_main_context_iteration(nullptr, false);
            g_autofree char *visible = vte_terminal_get_text_format(vte, VTE_FORMAT_TEXT);
            if (visible && string_view(visible).find(marker) != string_view::npos)
                return;
            g_usleep(1000);
        }
        g_autofree char *last = vte_terminal_get_text_format(vte, VTE_FORMAT_TEXT);
        cerr << "Missing marker " << marker << " in " << vte_terminal_get_column_count(vte) << "x"
             << vte_terminal_get_row_count(vte) << " bytes " << strlen(last) << "\n";
        assert(false && "VTE did not consume synthetic output");
    }
};

bool color(int64_t c) {
    return (-1 <= c && c <= 255) || (0x1000000 <= c && c <= 0x1ffffff);
}

struct Frame {
    JsonObject *data;
    string revision, text;
    vector<string> rows;
    unsigned cursors = 0, history = 0;
    bool styled = false;
    Frame(VteTerminal *vte, uint32_t generation, bool writable, PhoneHistory opt = {})
        : data(phone_frame(vte, generation, writable, opt)),
          revision(json_object_get_string_member(data, "revision")) {
        assert(json_object_get_size(data) == 8);
        assert(revision.size() == 16 && revision.find_first_not_of("0123456789abcdef") == string::npos);
        assert(json_object_get_int_member(data, "generation") == generation);
        assert(json_object_get_boolean_member(data, "writable") == writable);
        history = json_object_get_int_member(data, "history");
        assert(history <= 48 && (opt.enabled || !history));
        auto cols = json_object_get_int_member(data, "cols");
        assert(1 <= cols && cols <= 512);
        auto *lines = json_object_get_array_member(data, "rows");
        assert(1 <= json_array_get_length(lines) && json_array_get_length(lines) <= 160);
        assert(history < json_array_get_length(lines));
        size_t runs = 0;
        for (unsigned y = 0; y < json_array_get_length(lines); ++y) {
            string row;
            auto *line = json_array_get_array_element(lines, y);
            for (unsigned x = 0; x < json_array_get_length(line); ++x) {
                auto *r = json_array_get_array_element(line, x);
                assert(json_array_get_length(r) == 4);
                string_view s = json_array_get_string_element(r, 0);
                auto fg = json_array_get_int_element(r, 1);
                auto bg = json_array_get_int_element(r, 2);
                auto flags = json_array_get_int_element(r, 3);
                assert(color(fg) && color(bg) && flags >= 0 && flags <= 63);
                if (flags & 16) {
                    assert(y >= history);
                    ++cursors;
                }
                if (s == "RGB" && fg == 0x116fcea && bg == 0x1010203 && flags == (1 | 8 | 32))
                    styled = true;
                assert(g_utf8_validate(s.data(), s.size(), nullptr));
                for (const char *p = s.data(); *p; p = g_utf8_next_char(p)) {
                    auto c = g_utf8_get_char(p);
                    assert(!g_unichar_iscntrl(c) && c != 0x61c && c != 0x200e && c != 0x200f &&
                           (c < 0x2028 || c > 0x202e) && (c < 0x2066 || c > 0x2069));
                }
                row += s;
                ++runs;
            }
            rows.push_back(row);
            text += row;
        }
        assert(cursors <= 1 && runs <= 4096 + 3 * 160 && text.size() <= 128 * 1024);
        g_autoptr(JsonNode) node = json_node_new(JSON_NODE_OBJECT);
        json_node_set_object(node, data);
        g_autofree char *encoded = json_to_string(node, false);
        assert(strlen(encoded) + 32 < 512 * 1024);
    }
    ~Frame() { json_object_unref(data); }
};

void normal() {
    Fixture f(40, 7);
    f.write("hello 世界 <&>\r\n\033[1;3;4;38;2;22;252;234;48;2;1;2;3mRGB\033[0m\r\n"
            "\033]2;never-title\007\033]8;;https://example.invalid/\033\\link\033]8;;\033\\"
            "\tX\u061c\u200e\u200f\u2028\u202e\u2066\u2069Z\r\nmarker",
            "marker");
    Frame a(f.vte, UINT32_MAX, false);
    assert(!json_object_get_boolean_member(a.data, "alternate"));
    assert(!json_object_get_boolean_member(a.data, "clipped"));
    assert(a.rows[0] == "hello 世界 <&>" && a.rows[1] == "RGB");
    assert(a.styled && a.cursors == 1);
    assert(a.text.find("example.invalid") == string::npos && a.text.find("never-title") == string::npos);
    assert(a.text.find("link") != string::npos);
    assert(Frame(f.vte, UINT32_MAX, false).revision == a.revision);
    assert(Frame(f.vte, UINT32_MAX, true).revision != a.revision);
    assert(Frame(f.vte, 0, false).revision != a.revision);
    f.write("\033[?1049h\033[Halternate", "alternate");
    g_object_set_data(G_OBJECT(f.vte), "temper-phone-alternate", GINT_TO_POINTER(1));
    Frame alt(f.vte, UINT32_MAX, false);
    assert(json_object_get_boolean_member(alt.data, "alternate"));
    assert(alt.text.find("alternate") != string::npos && alt.text.find("hello") == string::npos);
    f.write("\033[?1049l", "marker");
    g_object_set_data(G_OBJECT(f.vte), "temper-phone-alternate", nullptr);
    f.write(string(50, '\n') + "\rnew-visible", "new-visible");
    Frame b(f.vte, UINT32_MAX, false);
    assert(b.text.find("new-visible") != string::npos && b.text.find("marker") == string::npos);
    assert(a.revision != b.revision);
}

void bounded_history() {
    for (int count : {75, 5000}) {
        Fixture f(40, 7);
        vte_terminal_set_scrollback_lines(f.vte, 100);
        string data;
        for (int i = 0; i < count; ++i)
            data += "line-" + to_string(i) + "\r\n";
        f.write(data + "prompt", "prompt");
        Frame live(f.vte, 1, false);
        Frame page(f.vte, 1, false, {true});
        assert(live.rows.size() == 7 && page.history == 48 && page.rows.size() == 55);
        assert(page.revision != live.revision && page.cursors == 1);
        for (int i = 0; i < 54; ++i)
            assert(page.rows[i] == "line-" + to_string(count - 54 + i));
        assert(page.rows.back().starts_with("prompt"));
        vector<Block> cards = {{"before", "old", "secret", 0, 0, 0, 1},
                               {"never send", "one\n\t中文\u202e", "hidden", 0, 0, 0, 2},
                               {"omit", "missing", "hidden", 0, 0, 0, 3, false},
                               {"last", "two\n", "secret", 0, 0, 0, 4}};
        PhoneCardTail buffer;
        buffer.after = 1;
        set<uint64_t> expanded = {1, 2, 3, 4};
        for (auto &b : cards)
            buffer.append(f.vte, b);
        PhoneHistory context{true, &buffer, &expanded};
        Frame card(f.vte, 1, false, context);
        assert(card.history == 3 && card.rows[0] == "one" && card.rows[1] == "        中文 " &&
               card.rows[2] == "two");
        assert(card.text == "one        中文 two" + live.text);
        expanded.clear();
        assert(Frame(f.vte, 1, false, context).revision == live.revision);
        cards.push_back({"omit", "never" + string(90000, 'a') + "tail", {}, 0, 0, 0, 5});
        buffer.append(f.vte, cards.back());
        expanded = {1, 2, 3, 4, 5};
        Frame tail(f.vte, 1, false, context);
        assert(tail.history == 48 && tail.text.ends_with("tail" + live.text));
        assert(tail.text.size() <= 32 * 1024 + live.text.size());
        assert(json_object_get_boolean_member(tail.data, "clipped"));
        expanded.erase(5);
        assert(Frame(f.vte, 1, false, context).history == 0); // no backfill
        expanded.insert(5);
        g_object_set_data(G_OBJECT(f.vte), "temper-phone-alternate", GINT_TO_POINTER(1));
        assert(Frame(f.vte, 1, false, context).history == 0);
        assert(Frame(f.vte, 1, false, {true}).history == 0);
    }
}

void ambiguous_history() {
    Fixture f(40, 7);
    vte_terminal_set_scrollback_lines(f.vte, 100);
    string data(300, '\n');
    data += "before-limit\r\n";
    for (int i = 0; i < 54; ++i)
        data += "repeated\r\n";
    f.write(data + "repeated\033[2A", "repeated");
    Frame page(f.vte, 1, false, {true});
    assert(!page.history && page.text.find("before-limit") == string::npos);
}

void decoration_limit() {
    Fixture f(128, 50);
    string data;
    for (int y = 0; y < 49; ++y) {
        for (int i = 0; i < 60; ++i)
            data += "\033[31mX\033[32mY";
        data += "\033[0m\r\n";
    }
    f.write(data + "end", "end");
    Frame a(f.vte, 1, false);
    assert(json_object_get_boolean_member(a.data, "clipped"));
    assert(a.rows.front().size() == 120 && a.text.find("end") != string::npos);
}

void limits() {
    Fixture f(520, 161);
    string data = "oldest\r\n";
    string line;
    for (int i = 0; i < 500; ++i)
        line += "a\u0301";
    for (int i = 0; i < 159; ++i)
        data += line + "\r\n";
    data += "newest" + string(506, 'x') + "discard";
    f.write(data, "discard");
    Frame a(f.vte, 42, false);
    assert(a.rows.size() == 160 && json_object_get_int_member(a.data, "cols") == 512);
    assert(json_object_get_boolean_member(a.data, "clipped"));
    assert(a.text.size() > 127 * 1024);
    assert(a.text.find("oldest") == string::npos && a.text.find("discard") == string::npos);
    assert(a.text.find("newest") != string::npos);
}
} // namespace

int main() {
    if (!gtk_init_check()) {
        cout << "Use Xvfb to test VTE phone frames\n";
        return 0;
    }
    normal();
    bounded_history();
    ambiguous_history();
    decoration_limit();
    limits();
    cout << "Phone screen checks passed\n";
}
