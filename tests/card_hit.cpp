#include "card_hit.hpp"
#include "block_filter.hpp"
#include <cassert>
#include <iostream>

using namespace temper;
using namespace std;

int main() {
    if (!gtk_init_check())
        return 0;

    auto *win = GTK_WINDOW(gtk_window_new());
    auto *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_window_set_child(win, card);
    auto *head = gtk_button_new_with_label("command");
    gtk_box_append(GTK_BOX(card), head);
    auto *out = gtk_label_new("");
    auto *label = GTK_LABEL(out);
    gtk_widget_add_css_class(out, "monospace");
    gtk_label_set_selectable(label, true);
    gtk_label_set_wrap(label, true);
    gtk_label_set_max_width_chars(label, 70);
    gtk_box_append(GTK_BOX(card), out);
    gtk_window_present(win);
    gtk_widget_grab_focus(head);
    Block record{"", "中文\nα hit 😁 hit\n", "/tmp", 0, 0, 0, 123};
    auto preview = [&] { gtk_label_set_text(label, block_preview(record.output).c_str()); };
    preview();
    SearchPreview snapshot({record});
    assert(snapshot.find("hit", false, true).empty() && snapshot.hits().size() == 2);
    const auto &doc = snapshot.documents().front();
    auto hit = snapshot.hits().back();
    auto mark = [&] { return mark_card_hit(card, record, doc, hit); };
    auto attrs = [&] { return gtk_label_get_attributes(label); };
    assert(!mark_card_hit(nullptr, record, doc, hit));
    auto altered = doc;
    altered.output = false;
    assert(!mark_card_hit(card, record, altered, hit));
    ++record.id;
    assert(!mark());
    --record.id;
    hit.begin = -1;
    assert(!mark());
    hit = snapshot.hits().back();
    hit.end = 10000;
    assert(!mark());
    hit = snapshot.hits().back();
    ++hit.line;
    assert(!mark());
    hit = snapshot.hits().back();
    gtk_widget_set_visible(out, false);
    assert(!mark() && !gtk_widget_get_visible(out));
    gtk_widget_set_visible(out, true);
    g_object_set_data(G_OBJECT(out), "temper-card-filtered", GINT_TO_POINTER(1));
    assert(!mark());
    assert(g_object_get_data(G_OBJECT(out), "temper-card-filtered"));
    g_object_set_data(G_OBJECT(out), "temper-card-filtered", nullptr);
    gtk_label_set_text(label, "other hit");
    assert(!mark() && !attrs());
    preview();

    g_autoptr(PangoAttrList) base = pango_attr_list_new();
    pango_attr_list_insert(base, pango_attr_weight_new(PANGO_WEIGHT_BOLD));
    gtk_label_set_attributes(label, base);
    gtk_label_select_region(label, 0, 1);
    auto *clipboard = gtk_widget_get_clipboard(out);
    gdk_clipboard_set_text(clipboard, "test sentinel");
    auto *saved = gdk_clipboard_get_content(clipboard);
    auto *primary = gtk_widget_get_primary_clipboard(out);
    auto *selection = gdk_clipboard_get_content(primary);
    auto unchanged = [&] {
        int a, b;
        assert(gtk_label_get_selection_bounds(label, &a, &b) && a == 0 && b == 1);
        assert(gtk_window_get_focus(win) == head);
        assert(gdk_clipboard_get_content(clipboard) == saved);
        assert(gdk_clipboard_get_content(primary) == selection);
    };
    assert(mark_card_hit(card, record, doc, snapshot.hits().front()) && mark());
    unchanged();
    auto *list = pango_attr_list_get_attributes(attrs());
    assert(g_slist_length(list) == 2);
    bool found = false;
    for (auto *item = list; item; item = item->next) {
        auto *attr = static_cast<PangoAttribute *>(item->data);
        if (attr->klass->type == PANGO_ATTR_UNDERLINE) {
            found = true;
            assert(attr->start_index == record.output.rfind("hit"));
            assert(attr->end_index == attr->start_index + 3);
        }
        pango_attribute_destroy(attr);
    }
    g_slist_free(list);
    assert(found);
    auto deadline = g_get_monotonic_time() + 3000000;
    while (attrs() != base && g_get_monotonic_time() < deadline) {
        g_main_context_iteration(nullptr, false);
        g_usleep(1000);
    }
    assert(attrs() == base);
    unchanged();

    assert(mark());
    gtk_label_set_text(label, "filtered text");
    assert(attrs() == base);
    preview();
    assert(mark());
    gtk_widget_set_visible(out, false);
    assert(attrs() == base);
    gtk_widget_set_visible(out, true);
    assert(mark());
    gtk_label_set_attributes(label, nullptr);
    gtk_label_set_text(label, "other text");
    assert(!attrs());

    auto test = [&](string text, const string &query, bool truncated = false) {
        record.output = std::move(text);
        record.output_truncated = truncated;
        preview();
        SearchPreview p({record});
        assert(p.find(query, false, true).empty());
        return mark_card_hit(card, record, p.documents().front(), p.hits().back());
    };
    assert(!test("hit\x1b[31m\n", "hit"));
    assert(!test("a\r\nhit", "hit"));
    assert(!test("a\xef\xbf\xbdhit", "hit"));
    assert(!test("e\u0301", "e"));
    assert(test("e\u0301", "e\u0301"));
    assert(test("hit\n\x1b[31m", "hit"));
    assert(!test(string(4095, 'x') + "字", "字"));
    assert(!test(string(24, '\n') + "\n… Open Review for retained output", "Review"));
    assert(!test("[... truncated ...]\npartial hit\nok\n", "hit", true));
    assert(test("[... truncated ...]\npartial\nhit\n", "hit", true));
    assert(test("字" + string(4096, 'x'), "字"));
    assert(test("hit\n" + string(26, '\n'), "hit"));
    auto *pending = g_object_get_data(G_OBJECT(out), "temper-card-hit");
    assert(pending && g_main_context_find_source_by_user_data(nullptr, pending));
    gtk_window_destroy(win);
    assert(!g_main_context_find_source_by_user_data(nullptr, pending));
    cout << "PASS card hit offsets, visibility, privacy of selections, expiry and cleanup\n";
}
