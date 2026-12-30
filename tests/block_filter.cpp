#include "block_filter.hpp"
#include "window.hpp"
#include <cassert>

using namespace temper;
using namespace temper::ui;
using namespace std;

int main() {
    const string lines = "Straße\nOK\nstrasse\n错误：磁盘\nOK";
    assert(block_preview(lines) == lines);
    assert(block_preview("one\n\n") == "one\n");
    assert(block_preview(lines, "STRASSE") == "Straße\nstrasse\n");
    assert(block_preview(lines, "strasse", true) == "strasse\n");
    assert(block_preview(lines, "ok", false, true) == "Straße\nstrasse\n错误：磁盘\n");
    assert(block_preview(lines, "磁盘") == "错误：磁盘\n");
    assert(block_preview(lines, ".*") == "No matching lines");
    assert(block_preview("ab\ncd", "bc") == "No matching lines");
    auto long_line = string(4095, 'x') + "字\nneedle";
    auto clipped = block_preview(long_line);
    assert(g_utf8_validate(clipped.c_str(), -1, nullptr));
    assert(clipped == string(4095, 'x') + "\n… Open Review for retained output");
    assert(block_preview(long_line, "needle") == "needle");
    string many;
    for (int n = 0; n < 24; ++n)
        many += "row\n";
    assert(block_preview(many + "more", "row") == many);
    assert(block_preview(many + "row\n", "row").find("Open Review") != string::npos);
    if (!gtk_init_check())
        return 0;

    auto *window = GTK_WINDOW(gtk_window_new());
    Pane p;
    p.mode = "chat";
    p.term = make_shared<Terminal>();
    p.root = column();
    gtk_window_set_child(window, p.root);
    p.list = column();
    p.feed = add(p.root, scroll(p.list));
    add(p.root, p.term->widget());
    auto append_card = [&](string text) {
        auto *card = add(p.list, column());
        add(card, row());
        add(card, label(block_preview(text)));
        return card;
    };
    p.blocks.push_back({"a", "abc", "/work", 0, 0, 0, 1});
    p.blocks.push_back({"b", lines, "/work", 0, 0, 0, 2});
    auto *first = append_card("abc");
    auto *last = append_card(lines);
    auto *output = gtk_widget_get_last_child(last);
    auto filtered = [&] { return g_object_get_data(G_OBJECT(output), "temper-card-filtered") != nullptr; };
    auto shown = [&] { return string(gtk_label_get_text(GTK_LABEL(output))); };
    visible(output, false);
    gtk_window_present(window);
    assert(toggle_block_filter(&p));
    assert(!block_filter_state(first) && block_filter_state(last)->open);
    assert(gtk_widget_get_last_child(last) == output && gtk_widget_get_visible(output) && filtered());
    auto *entry = gtk_widget_get_first_child(gtk_widget_get_prev_sibling(output));
    gtk_editable_set_text(GTK_EDITABLE(entry), "strasse");
    assert(shown() == "Straße\nstrasse\n" && p.blocks.back().output == lines);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(gtk_widget_get_next_sibling(entry)), true);
    assert(shown() == "strasse\n");
    auto state = block_filter_state(last);
    assert(state && state->open && state->match_case && state->query == "strasse");
    gtk_box_remove(GTK_BOX(p.list), last);
    last = append_card(lines);
    output = gtk_widget_get_last_child(last);
    visible(output, false);
    restore_block_filter(&p, last, *state);
    assert(filtered() && !gtk_widget_get_visible(output) && shown() == "strasse\n");
    assert(toggle_block_filter(&p) && !filtered() && shown() == lines);
    assert(!block_filter_state(last)->open && block_filter_state(last)->query == "strasse");
    assert(toggle_block_filter(&p) && filtered() && shown() == "strasse\n");
    p.index = 0;
    p.mode = "block";
    assert(toggle_block_filter(&p) && block_filter_state(first)->open);
    p.running = true;
    assert(!toggle_block_filter(&p));
    p.running = false;
    p.mode = "shell";
    assert(!toggle_block_filter(&p));
    gtk_window_destroy(window);
}
