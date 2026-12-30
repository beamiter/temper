#include "vim_view.hpp"
#include "ide.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>

using namespace temper;
using namespace std;

namespace {
bool until(const function<bool()> &done) {
    auto end = g_get_monotonic_time() + 15 * G_USEC_PER_SEC;
    while (!done() && g_get_monotonic_time() < end) {
        g_main_context_iteration(nullptr, false);
        g_usleep(1000);
    }
    return done();
}

struct Ink {
    int left = 0, visual = 0, folded = 0, tail = 0, right = 0, nested = 0;
    bool visual_left = false, visual_right = false;
};
unsigned painted(GtkWidget *widget, Ink *ink = nullptr) {
    int width = gtk_widget_get_width(widget), height = gtk_widget_get_height(widget);
    if (!gtk_widget_get_mapped(widget) || width < 1 || height < 1)
        return 0;
    auto *drawable = gtk_widget_paintable_new(widget);
    auto *snapshot = gtk_snapshot_new();
    gdk_paintable_snapshot(drawable, snapshot, width, height);
    auto *node = gtk_snapshot_free_to_node(snapshot);
    g_object_unref(drawable);
    if (!node)
        return 0;
    auto *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
    auto *cr = cairo_create(surface);
    gsk_render_node_draw(node, cr);
    gsk_render_node_unref(node);
    cairo_destroy(cr);
    cairo_surface_flush(surface);
    unsigned sum = 0;
    auto *bytes = cairo_image_surface_get_data(surface);
    for (int i = 0; i < height * cairo_image_surface_get_stride(surface); ++i)
        sum = sum * 31 + bytes[i];
    if (ink) {
        auto *pixels = reinterpret_cast<unsigned *>(bytes);
        for (int i = 0; i < width * height; ++i) {
            switch (pixels[i] & 0xffffff) {
            case 0x204060:
                ++ink->left;
                break;
            case 0x574b90:
                ++ink->visual;
                if (i % width < width / 2)
                    ink->visual_left = true;
                else
                    ink->visual_right = true;
                break;
            case 0x315a44:
                ++ink->folded;
                break;
            case 0x7b2662:
                ++ink->tail;
                break;
            case 0x91702f:
                ++ink->right;
                break;
            case 0x164099:
                ++ink->nested;
                break;
            }
        }
    }
    cairo_surface_destroy(surface);
    return sum;
}

void parse() {
    assert(vim::identifier("_value9") && vim::identifier(string(128, 'a')));
    for (auto *bad : {"", "9abc", "a b", "name|quit", "one\rtwo", "a\nb", "a.b", "é"})
        assert(!vim::identifier(bad));
    assert(!vim::identifier(string(129, 'a')) && !vim::identifier(string("a\0b", 3)));
    vim::Frame frame;
    const char *snapshot =
        R"([1,[1,1,"n",1,1],80,24,{"0":["#cccccc","#212334",0],"7":["#cc8040","",3]},[[1,1,80,[[0,2,0,"a "],[2,2,7,"文"]]]]])";
    assert(frame.receive(snapshot));
    assert(frame.rows.size() == 1 && frame.rows[0].runs[1].text == "文");
    assert(frame.styles.at(7).fg == "#cc8040" && frame.styles.at(7).flags == 3);
    assert(frame.receive(R"([2,[1,3,"i",1,3]])") && frame.x == 2 && frame.mode == "i");
    assert(!frame.receive(R"([2,[1,81,"n",1,1]])") && frame.rows.empty());
    for (auto *bad :
         {"[]", "{}", "invalid", "[1,[]]", "[2,[1,1,\"n\",1,1]]", R"([1,[1,1,"n",1,1],80,24,{},[]])",
          R"([1,[1,1,"n",1,1],80,24,{"0":["","",0]},[[1,1,80,[[0,81,0,"x"]]]]])"})
        assert(!frame.receive(bad) && frame.rows.empty());
    // Disjoint screen spans may share a row, including in reverse order.
    assert(frame.receive(
        R"([1,[1,6,"b",2,4,2],10,8,{"0":["","",0],"3":["","#574b90",0]},[[1,6,5,[[0,2,0,"文"]],[0,2,3]],[1,1,4,[]],[2,1,4,[]]]])"));
    assert(frame.cursor_cells == 2 && frame.rows[0].selection_width == 2 &&
           frame.rows[0].selection_style == 3);
    for (auto *bad : {R"([1,[1,1,"n",1,1],10,3,{"0":["","",0]},[[1,6,5,[]],[1,1,6,[]]]])",
                      R"([1,[1,1,"V",1,1],10,3,{"0":["","",0]},[[1,2,5,[],[4,2,0]]]])",
                      R"([1,[1,1,"v",1,1],10,3,{"0":["","",0]},[[1,1,5,[],[2,1,8]]]])",
                      R"([1,[1,10,"n",1,1,2],10,3,{"0":["","",0]},[[1,1,10,[]]]])"})
        assert(!frame.receive(bad) && frame.rows.empty());
    assert(frame.receive(snapshot));
    assert(frame.receive("[0]") && frame.rows.empty());
}

GtkWidget *child(GtkWidget *root, const char *caption) {
    if (!caption ? GTK_IS_ENTRY(root)
                 : GTK_IS_BUTTON(root) && !g_strcmp0(gtk_button_get_label(GTK_BUTTON(root)), caption))
        return root;
    for (auto *w = gtk_widget_get_first_child(root); w; w = gtk_widget_get_next_sibling(w))
        if (auto *result = child(w, caption))
            return result;
    return nullptr;
}

void language(VteTerminal *vte, GtkMenuButton *code, const string &dir) {
    using A = vim::LanguageAction;
    auto request = [&](A action = A::Inspect, unsigned ticket = 0, string_view name = {}) {
        vim::LanguageReply reply;
        vim::language_request(vte, action, ticket, name, [&](vim::LanguageReply r) { reply = r; });
        assert(until([&] { return !reply.status.empty(); }));
        return reply;
    };
    auto send = [vte](const char *keys) { vte_terminal_feed_child(vte, keys, -1); };
    auto wait_for = [&](const string &symbol, const string &caps) {
        vim::LanguageReply reply;
        assert(until([&] {
            reply = request();
            return reply.status == "ready" && reply.symbol == symbol && reply.capabilities == caps;
        }));
        return reply.ticket;
    };
    send(":only!\r:enew!\r:set hidden tags=./tags\r:call setline(1, ['alpha', 'beta', 'gamma'])\rgg0");
    wait_for("alpha", "00000");
    ofstream(dir + "/tags") << "alpha\tright.txt\t2;\"\tf\n";
    auto ticket = wait_for("alpha", "20000");
    assert(request(A::Definition, ticket).status == "tag");
    wait_for("second", "20000");
    send(":pop\r");
    wait_for("alpha", "20000");

    // Real Vim commands, no language server, changes in the scratch buffer only.
    send(":command! LspGotoDefinition call cursor(2,1)\r"
         ":command! LspHover call cursor(3,1)\r"
         ":command! LspShowReferences call cursor(1,1)\r"
         ":command! LspFormat call setline(1,'formatted')\r"
         ":command! -nargs=1 LspRename call setline(1,<q-args>)\r");
    ticket = wait_for("alpha", "11111");
    assert(request(A::Definition, ticket).status == "sent");
    ticket = wait_for("beta", "11111");
    assert(request(A::Hover, ticket).status == "sent");
    ticket = wait_for("gamma", "11111");
    assert(request(A::References, ticket).status == "sent");
    ticket = wait_for("alpha", "11111");
    assert(request(A::Rename, ticket, "name|quit").status == "invalid");
    assert(request(A::Format, ticket).status == "sent");
    assert(request(A::Rename, ticket, "wrong").status == "changed");
    wait_for("formatted", "11111");
    send("u");
    wait_for("alpha", "11111");
    send(":set readonly\r");
    wait_for("alpha", "11100");
    send(":set noreadonly\r");
    wait_for("alpha", "11111");
    send(":");
    assert(until([&] { return request().status == "busy"; }));
    send("\033");
    wait_for("alpha", "11111");

    auto open = [&](const char *title) {
        auto *windows = gtk_window_get_toplevels();
        auto count = g_list_model_get_n_items(windows);
        gtk_menu_button_popup(code);
        auto *popup = GTK_WIDGET(gtk_menu_button_get_popover(code));
        GtkWidget *button = nullptr;
        assert(until([&] { return (button = child(popup, title)) && gtk_widget_is_sensitive(button); }));
        g_signal_emit_by_name(button, "clicked");
        assert(until([&] { return g_list_model_get_n_items(windows) == count + 1; }));
        return GTK_WIDGET(g_list_model_get_item(windows, count));
    };
    g_autoptr(GtkWidget) format = open("Format buffer…");
    g_signal_emit_by_name(child(format, "Cancel"), "clicked");
    wait_for("alpha", "11111");
    g_autoptr(GtkWidget) rename = open("Rename symbol…");
    auto *entry = child(rename, nullptr);
    auto *apply = child(rename, "Rename");
    assert(entry && apply && !gtk_widget_is_sensitive(apply));
    gtk_editable_set_text(GTK_EDITABLE(entry), "bad|quit");
    assert(!gtk_widget_is_sensitive(apply));
    gtk_editable_set_text(GTK_EDITABLE(entry), "new_name");
    assert(gtk_widget_is_sensitive(apply));
    g_signal_emit_by_name(apply, "clicked");
    wait_for("new_name", "11111");
    send("u");
    wait_for("alpha", "11111");
}

void mapped() {
    auto *vim = g_find_program_in_path("vim");
    if (!vim || !gtk_init_check()) {
        g_free(vim);
        cout << "Run with Xvfb and Vim 9.1 to test native Vim rendering\n";
        return;
    }
    g_free(vim);
    int status = 0;
    if (!g_spawn_command_line_sync(
            "vim -Nu NONE -n -i NONE -es -c \"if !has('patch-9.1.0') || !has('channel') || "
            "!has('vim9script') || !has('timers') | cquit | endif\" -c qa",
            nullptr, nullptr, &status, nullptr) ||
        status) {
        cout << "Vim 9.1 with channels not installed\n";
        return;
    }
    auto *tmp = g_dir_make_tmp("temper-view-test-XXXXXX", nullptr);
    assert(tmp);
    string dir = tmp;
    g_free(tmp);
    auto path = dir + "/example.txt";
    ofstream(path) << "abc\n第二行\n" << string(125, 'w') << "TAIL\n";
    ofstream(dir + "/right.txt") << "RIGHT 中文 e\u0301\nsecond\n";
    ofstream(dir + "/nested.txt") << "NESTED\n";
    auto term = make_shared<Terminal>();
    auto *window = GTK_WINDOW(gtk_window_new());
    gtk_window_set_default_size(window, 760, 460);
    auto *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    auto *button = vim_render_switch(term->vte);
    gtk_window_set_child(window, box);
    auto *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_box_append(GTK_BOX(box), bar);
    gtk_box_append(GTK_BOX(bar), button);
    auto *status_label = gtk_label_new("Vim");
    gtk_box_append(GTK_BOX(bar), status_label);
    auto *code = vim_language_menu(term, window, status_label);
    gtk_box_append(GTK_BOX(bar), code);
    auto *overlay = GTK_OVERLAY(gtk_overlay_new());
    gtk_box_append(GTK_BOX(box), GTK_WIDGET(overlay));
    gtk_widget_set_vexpand(GTK_WIDGET(overlay), true);
    gtk_overlay_set_child(overlay, term->widget());
    vector<string> args{"vim", "--", path};
    ide_native(term, overlay, args);
    assert(args[1] == "-c");
    auto *view = gtk_widget_get_last_child(GTK_WIDGET(overlay));
    assert(!gtk_widget_get_can_target(view));
    args.insert(args.begin() + 1,
                {"-Nu", "NONE", "-n", "-i", "NONE", "-c", "syntax match Test /abc/", "-c",
                 "hi Test guibg=#204060 guifg=#ff3366 gui=bold", "-c",
                 "hi Visual guibg=#574b90 guifg=#ffffee gui=NONE | hi Folded guibg=#315a44 | hi Tail "
                 "guibg=#7b2662 | hi Other guibg=#91702f | hi Third guibg=#164099",
                 "-c", "syntax match Tail /TAIL/"});
    gtk_window_present(window);
    gtk_widget_grab_focus(term->widget());
    term->spawn(dir, args, false);
    auto active = [&] { return gtk_widget_get_visible(view) && painted(view) != 0; };
    if (!until(active)) {
        cerr << "No native Vim frame. Terminal reports:\n" << term->text() << endl;
        abort();
    }
    Ink styled;
    auto before = painted(view, &styled);
    assert(styled.left && styled.tail);
    auto send = [&](const char *keys) { vte_terminal_feed_child(term->vte, keys, -1); };
    send("AMODIFIED");
    assert(until([&] {
        return active() && painted(view) != before && term->text().find("abcMODIFIED") != string::npos;
    }));
    send("\033:write\r");
    assert(until([&] {
        string s;
        getline(ifstream(path), s);
        return s == "abcMODIFIED";
    }));
    send(":");
    assert(until([&] { return !gtk_widget_get_visible(view); }));
    send("\033");
    assert(until(active));
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(button), false);
    assert(until([&] { return !gtk_widget_get_visible(view); }));
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(button), true);
    assert(until(active));
    const int cell = int(vte_terminal_get_char_width(term->vte) * vte_terminal_get_char_height(term->vte));
    auto expect = [&](const char *keys, auto check) {
        send(keys);
        Ink last;
        if (!until([&] {
                last = {};
                return gtk_widget_get_visible(view) && painted(view, &last) && check(last);
            })) {
            cerr << "Native Vim paint missing after " << keys << " · colors " << last.left << " "
                 << last.visual << " " << last.folded << " " << last.tail << " " << last.right << " "
                 << last.nested << "\n"
                 << term->text() << endl;
            abort();
        }
    };
    auto plain = [](Ink i) { return !i.visual && i.left; };
    expect("gg0v4l", [=](Ink i) { return i.visual >= 2 * cell; });
    expect("\033", plain);
    expect("gg0Vj", [=](Ink i) { return i.visual >= 8 * cell; });
    expect("\033", plain);
    expect("gg0\0262lj", [=](Ink i) { return i.visual >= cell && i.visual < 8 * cell; });
    expect("\033", plain);
    expect(":2,3fold\r", [=](Ink i) { return i.folded > 12 * cell && !i.tail; });
    expect("2Gzv", [](Ink i) { return !i.folded && i.tail; });
    expect(":set nowrap\rG$", [](Ink i) { return !i.left && i.tail; });
    expect("gg0", [](Ink i) { return i.left && !i.tail; });
    // Vim renders a selection in both views of one buffer, but not in a
    // different buffer. The active cursor still belongs to just one split.
    expect(":vsplit\rgg0v4l", [](Ink i) { return i.visual_left && i.visual_right; });
    expect("\033:close\r", plain);
    expect(":vsplit right.txt\r:syntax match Other /RIGHT/\r", [](Ink i) { return i.left && i.right; });
    expect("gg0v4l", [](Ink i) { return i.left && i.visual && !i.right; });
    expect("\033:split nested.txt\r:syntax match Third /NESTED/\r",
           [](Ink i) { return i.left && i.right && i.nested && !i.visual; });
    auto native_splits = [](Ink i) { return i.left && i.right && i.nested; };
    send(":call win_execute(win_getid(2), 'setlocal conceallevel=2')\r");
    assert(until([&] { return !gtk_widget_get_visible(view); }));
    expect(":call win_execute(win_getid(2), 'setlocal conceallevel=0')\r", native_splits);
    send(":let g:panel = popup_create('floating help', {})\r");
    assert(until([&] { return !gtk_widget_get_visible(view); }));
    expect(":call popup_hide(g:panel)\r", native_splits);
    send(":call popup_show(g:panel)\r");
    assert(until([&] { return !gtk_widget_get_visible(view); }));
    expect(":call popup_clear()\r", native_splits);
    language(term->vte, GTK_MENU_BUTTON(code), dir);
    send(":qa!\r");
    assert(until([&] { return !term->alive(); }));
    gtk_window_destroy(window);
    weak_ptr<Terminal> weak = term;
    term.reset();
    assert(weak.expired());
    filesystem::remove_all(dir);
}
} // namespace
int main() {
    parse();
    mapped();
}
