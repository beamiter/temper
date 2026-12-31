#include "vim_view.hpp"
#include "ide.hpp"
#include "project_search.hpp"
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
    int popup = 0, over = 0, menu = 0, chosen = 0;
    int track = 0, thumb = 0;
    int menu_y = -1, chosen_y = -1, thumb_y = -1;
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
            case 0x428a91:
                ++ink->popup;
                break;
            case 0x6c4172:
                ++ink->over;
                break;
            case 0x23494a:
                if (ink->menu++ == 0)
                    ink->menu_y = i / width;
                break;
            case 0x961635:
                if (ink->chosen++ == 0)
                    ink->chosen_y = i / width;
                break;
            case 0x223344:
                ++ink->track;
                break;
            case 0xfacade:
                if (ink->thumb++ == 0)
                    ink->thumb_y = i / width;
                break;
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
    // Overlays can overlap other overlays and the cursor, never escape the viewport.
    assert(frame.receive(
        R"([1,[1,3,"i",1,3],10,4,{"0":["","",0]},[[1,1,10,[]]],[[1,2,4,0,"中文"],[1,3,1,0,"a"]]])"));
    assert(frame.overlays.size() == 2 && frame.overlays[1].run.x == 2);
    assert(frame.receive(R"([2,[1,4,"i",1,4]])") && frame.overlays.size() == 2);
    for (auto *bad : {R"([1,[1,1,"n",1,1],10,3,{"0":["","",0]},[[1,1,5,[]]],[[1,9,3,0,"abc"]]])",
                      R"([1,[1,1,"n",1,1],10,3,{"0":["","",0]},[[1,1,5,[]]],[[4,1,1,0,"a"]]])",
                      R"([1,[1,1,"n",1,1],10,3,{"0":["","",0]},[[1,1,5,[]]],[[1,1,1,3,"a"]]])"})
        assert(!frame.receive(bad) && frame.overlays.empty());
    assert(frame.receive(snapshot) && frame.overlays.empty());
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

void shortcuts() {
    for (auto text : {"", "0", "-1", "+2", "1:0", "1:", ":2", "3:4:5", "2:3|q", "1\n", "1:\r3", "2147483648",
                      "1:2147483648", "42abc", "４"})
        assert(!vim::parse_position(text));
    assert(!vim::parse_position(string_view("1\0", 2)));
    auto pos = vim::parse_position(" 002 : 2147483647 ");
    assert(pos && pos->line == 2 && pos->column == G_MAXINT && !pos->ticket);
    assert(vim::parse_position("42")->column == 1);

    Config cfg;
    constexpr auto shifted = GDK_CONTROL_MASK | GDK_SHIFT_MASK;
    assert(ide_shortcut(cfg, GDK_KEY_G, shifted) == IdeAction::GoTo);
    assert(ide_shortcut(cfg, GDK_KEY_Left, GDK_ALT_MASK) == IdeAction::Back);
    assert(ide_shortcut(cfg, GDK_KEY_Right, GDK_ALT_MASK) == IdeAction::Forward);
    assert(ide_shortcut(cfg, GDK_KEY_F8, 0) == IdeAction::NextDiagnostic);
    assert(ide_shortcut(cfg, GDK_KEY_F8, GDK_SHIFT_MASK) == IdeAction::PreviousDiagnostic);
    assert(ide_shortcut(cfg, GDK_KEY_s, GDK_CONTROL_MASK) == IdeAction::Save);
    assert(ide_shortcut(cfg, GDK_KEY_S, shifted) == IdeAction::SaveAll);
    assert(ide_shortcut(cfg, GDK_KEY_W, shifted) == IdeAction::CloseBuffer);
    assert(ide_shortcut(cfg, GDK_KEY_O, shifted) == IdeAction::OpenFileDialog);
    for (auto key : {GDK_KEY_g, GDK_KEY_w, GDK_KEY_o, GDK_KEY_p})
        assert(!ide_shortcut(cfg, key, GDK_CONTROL_MASK));
    cfg.keybindings = {{"vim_goto_line", "F7"}, {"vim_next_diagnostic", ""}};
    assert(!ide_shortcut(cfg, GDK_KEY_G, shifted) && !ide_shortcut(cfg, GDK_KEY_F8, 0));
    assert(ide_shortcut(cfg, GDK_KEY_F7, 0) == IdeAction::GoTo);
    cfg.keybindings["vim_build"] = "Ctrl+S";
    auto keys =
        ide_shortcuts(cfg, [](guint key, guint mods) { return key == GDK_KEY_Left && mods == GDK_ALT_MASK; });
    auto find = [&](string id) {
        for (const auto &key : keys)
            if (key.id == id)
                return key;
        abort();
    };
    assert(find("vim_goto_line").chord == "F7" && find("vim_goto_line").status == "Custom");
    assert(find("vim_next_diagnostic").status == "Disabled");
    assert(find("vim_navigate_back").status == "Workspace override");
    assert(find("vim_save").status == "Vim shortcut conflict");
    assert(find("vim_build").status == "Custom");
    assert(find("vim_quick_open").chord == "Ctrl+Shift+P");
    assert(find("vim_previous_buffer").chord == "Ctrl+Shift+PageUp");
}

void navigation(VteTerminal *vte, const string &dir) {
    auto at = [vte](int line, int column) {
        vim::Position pos;
        if (!until([&] {
                pos = vim::navigation_state(vte);
                return pos.ticket && pos.line == line && pos.column == column;
            })) {
            cerr << "Vim expected " << line << ':' << column << " but saw " << pos.line << ':' << pos.column
                 << " (ticket " << pos.ticket << ")\n";
            abort();
        }
        return pos;
    };
    auto request = [vte](IdeAction action, vim::Position target) {
        string status;
        vim::navigate(vte, action, target, [&](vim::LanguageReply reply) { status = reply.status; });
        assert(until([&] { return !status.empty(); }));
        return status;
    };
    // On startup the first paint can precede the final Normal-mode
    // notification. Observe an actual cursor round trip before capturing it.
    at(1, 1);
    vte_terminal_feed_child(vte, "2G0", -1);
    at(2, 1);
    vte_terminal_feed_child(vte, "gg0", -1);
    auto first = at(1, 1);
    auto destination = vim::Position{2, 4, first.ticket}; // second character of 第二行
    assert(request(IdeAction::GoTo, destination) == "moved");
    assert(request(IdeAction::Back, at(2, 4)) == "moved");
    assert(request(IdeAction::GoTo, destination) == "changed");
    assert(request(IdeAction::Forward, at(1, 1)) == "moved");
    at(2, 4);
    vte_terminal_feed_child(vte,
                            ":call setqflist([{'bufnr':bufnr(), 'lnum':1,'col':2},"
                            "{'bufnr':bufnr(), 'lnum':3,'col':3}])\rgg0",
                            -1);
    assert(request(IdeAction::NextDiagnostic, at(1, 1)) == "moved");
    assert(request(IdeAction::NextDiagnostic, at(3, 3)) == "end");
    assert(request(IdeAction::PreviousDiagnostic, at(3, 3)) == "moved");
    auto current = at(1, 2);
    vte_terminal_feed_child(vte, "i", -1);
    assert(until([&] { return !vim::navigation_state(vte).ticket; }));
    assert(request(IdeAction::Back, current) == "busy");
    assert(request(IdeAction::Save, current) == "busy");
    vte_terminal_feed_child(vte, "\033:set hidden\rgg0", -1);
    auto open = [vte](vim::Position target, const string &path) {
        string status;
        vim::open_file(vte, target, path, [&](vim::LanguageReply reply) { status = reply.status; });
        assert(until([&] { return !status.empty(); }));
        return status;
    };
    auto original = at(1, 1);
    string path = dir + "/汉 字  #% [file] |quit.txt";
    ofstream(path) << "test\nhello\n";
    filesystem::create_symlink(path, dir + "/link");
    filesystem::create_directory_symlink(dir, dir + "/subdir");
    for (const auto &bad : {dir, string("relative"), path + "\n", path + "\xff", dir + "/../example.txt",
                            dir + "/link", dir + "/subdir/example.txt", path + '\0' + "tail"})
        assert(open(original, bad) == "invalid");
    assert(open({2, 5, original.ticket}, path) == "moved");
    at(2, 5);
    assert(request(IdeAction::CloseBuffer, original) == "changed");
    vte_terminal_feed_child(vte, ":set nohidden\rA!\033", -1);
    auto modified = at(2, 6);
    assert(request(IdeAction::CloseBuffer, modified) == "modified");
    assert(open({0, 0, modified.ticket}, dir + "/example.txt") == "modified");
    auto contents = [&] {
        ifstream file(path);
        return string(istreambuf_iterator<char>(file), {});
    };
    assert(contents() == "test\nhello\n");
    assert(request(IdeAction::Save, modified) == "moved");
    assert(contents() == "test\nhello!\n");
    vte_terminal_feed_child(vte, "A!\033", -1);
    assert(request(IdeAction::SaveAll, at(2, 7)) == "moved");
    assert(contents() == "test\nhello!!\n");
    assert(request(IdeAction::CloseBuffer, at(2, 7)) == "moved");
    vte_terminal_feed_child(vte, ":set hidden\rgg0", -1);
    auto publish = [vte](unsigned ticket, const vector<project_search::Match> &items) {
        string status;
        vim::publish_search(vte, ticket, items, [&](vim::LanguageReply reply) { status = reply.status; });
        assert(until([&] { return !status.empty(); }));
        return status;
    };
    auto origin = at(1, 1);
    string second = dir + "/搜索  文.txt";
    ofstream(second) << "first\n第二行\n";
    vector<project_search::Match> hits{{dir + "/example.txt", 1, " 搜  索 ", 2}, {second, 2, "", 4}};
    assert(publish(first.ticket, hits) == "changed");
    assert(publish(origin.ticket, hits) == "moved");
    // A bad later row must not replace the valid list, even partially.
    assert(publish(origin.ticket, {hits[0], {dir + "/missing", 2, "", 1}}) == "invalid");
    assert(request(IdeAction::NextDiagnostic, origin) == "moved");
    assert(request(IdeAction::PreviousDiagnostic, at(2, 4)) == "moved");
    // Picking a result changes the native list index without another jump.
    assert(open({2, 4, at(1, 2).ticket}, second) == "moved");
    assert(request(IdeAction::PreviousDiagnostic, at(2, 4)) == "moved");
    at(1, 2);
    vte_terminal_feed_child(vte,
                            ":let q = getqflist({'title':1,'items':1})\r"
                            ":silent colder\r"
                            ":call writefile([q.title,q.items[0].text,q.items[1].text,"
                            "string(getqflist()[1].lnum)], 'search.txt')\rgg0",
                            -1);
    assert(until([&] {
        ifstream report(dir + "/search.txt");
        return string(istreambuf_iterator<char>(report), {}) == "Temper project search\n 搜  索 \n\n3\n";
    }));
    // :colder now owns the list. Even a matching location must leave its index alone.
    assert(open({3, 3, at(1, 1).ticket}, hits[0].path) == "moved");
    assert(request(IdeAction::NextDiagnostic, at(3, 3)) == "moved");
    vte_terminal_feed_child(vte, "gg0", -1);
    // Exceed a normal Unix socket send buffer with one complete 500-hit list.
    auto nested = filesystem::path(dir) / string(210, 'a') / string(220, 'b');
    filesystem::create_directories(nested);
    auto long_path = (nested / "search.txt").string();
    vector<project_search::Match> batch;
    ofstream output(long_path);
    for (int line = 1; line <= 500; ++line) {
        batch.push_back({long_path, line, string(150, 'x'), 1});
        output << batch.back().snippet << '\n';
    }
    output.close();
    assert(publish(at(1, 1).ticket, batch) == "moved");
    vte_terminal_feed_child(vte,
                            ":call writefile([string(len(getqflist())),string(getqflist()[499].lnum)],"
                            "'count.txt')\r2G0",
                            -1);
    assert(until([&] {
        ifstream report(dir + "/count.txt");
        return string(istreambuf_iterator<char>(report), {}) == "500\n500\n";
    }));

    // Read the actual editor list over the private channel. Slots are tied
    // to one response, even when the editor is still at the same position.
    auto list = [&](vim::Source kind, unsigned ticket) {
        optional<vim::Choices> rows;
        vim::list_choices(vte, ticket, kind, [&](vim::Choices received) { rows = std::move(received); });
        assert(until([&] { return bool(rows); }));
        return std::move(*rows);
    };
    auto select = [&](const vim::Target &target, unsigned ticket) {
        string status;
        vim::select_choice(vte, ticket, target, [&](vim::LanguageReply r) { status = r.status; });
        assert(until([&] { return !status.empty(); }));
        return status;
    };
    // Writing the marker happens during the Ex command. A *different*
    // cursor position proves its trailing Normal-mode input has run.
    auto home = at(2, 1);
    assert(vim::same_context(vte, home.ticket) && !vim::same_context(vte, first.ticket));
    // A new list request after immediate dismissal supersedes the first,
    // without accepting the abandoned reply as a different source.
    optional<vim::Choices> abandoned;
    vim::list_choices(vte, home.ticket, vim::Source::Windows,
                      [&](vim::Choices rows) { abandoned = std::move(rows); });
    auto many = list(vim::Source::Quickfix, home.ticket);
    assert(until([&] { return abandoned.has_value(); }) && !abandoned->error.empty());
    assert(many.error.empty() && many.capped && !many.items.empty() && many.items.size() < 500);
    assert(many.items.front().text == string(150, 'x') && many.items.front().path == long_path);
    auto doc = list(vim::Source::Document, home.ticket);
    assert(doc.items.size() == 1 && doc.items[0].path == dir + "/example.txt");
    assert(select(many.items.front(), home.ticket) == "changed");
    assert(!list(vim::Source::Quickfix, first.ticket).error.empty());

    ofstream(dir + "/replace.vim") << R"VIM(
func! Replace(timer)
    if filereadable('replace-now')
        call timer_stop(a:timer)
        call setqflist([{'bufnr':bufnr(),'lnum':1,'col':3,'text':'updated'}],'r')
        call writefile(['ready'],'changed.txt')
    endif
endfunc
call timer_start(25, 'Replace', {'repeat': -1})
)VIM";
    vte_terminal_feed_child(
        vte,
        ":source replace.vim\r"
        ":call setloclist(0,[{'bufnr':bufnr(),'lnum':3,'col':4,'text':\"note\\tsample\"}])\r"
        ":call setqflist([{'bufnr':bufnr(),'lnum':1,'col':2,'text':'previous'},"
        "{'bufnr':bufnr(),'lnum':2,'pattern':'^other$','text':'unknowable'}])\r"
        "gg0",
        -1);
    home = at(1, 1);
    auto old = list(vim::Source::FileIssues, home.ticket);
    assert(old.error.empty() && old.items.size() == 2);
    assert(old.items[0].text == "-  previous" && old.items[0].line == 1 && old.items[0].column == 2);
    assert(old.items[1].text == "-  note sample  ·  Location list" && old.items[1].line == 3 &&
           old.items[1].column == 4);
    auto peek = [&](const vim::Target &target) {
        optional<vim::Peek> result;
        vim::preview_choice(vte, home.ticket, target, [&](vim::Peek reply) { result = std::move(reply); });
        assert(until([&] { return result.has_value(); }));
        assert(vim::same_context(vte, home.ticket));
        return std::move(*result);
    };
    auto before = peek(old.items[0]);
    assert(before.error.empty() && !before.modified && before.line == 1 && before.lines.size() >= 3);
    // A plugin may mutate the list without moving the cursor or entering
    // command mode. This must invalidate the selection, not the view token.
    ofstream(dir + "/replace-now") << "ready\n";
    assert(until([&] { return filesystem::exists(dir + "/changed.txt"); }));
    assert(vim::same_context(vte, home.ticket));
    // Replacing quickfix must not invalidate the unchanged location list.
    assert(!peek(old.items[0]).error.empty());
    auto local = peek(old.items[1]);
    assert(local.error.empty() && local.line == 3 && local.lines == before.lines);
    assert(select(old.items[0], home.ticket) == "changed");
    auto refreshed = list(vim::Source::Quickfix, home.ticket);
    assert(refreshed.items.size() == 1 && refreshed.items[0].text == "updated");
    assert(select(refreshed.items[0], home.ticket) == "moved");
    auto selected = at(1, 3);
    auto diagnostics = list(vim::Source::Problems, selected.ticket);
    assert(diagnostics.items.size() == 1 && diagnostics.items[0].text == "note sample");
    assert(select(diagnostics.items[0], selected.ticket) == "moved");
    at(3, 4);

    // Recent edits use Vim's change list, including unsaved text. Document
    // symbols on disk must wait for a save, and no action may auto-save it.
    vte_terminal_feed_child(vte, "2G0Amarker\033gg0", -1);
    auto dirty = at(1, 1);
    assert(!list(vim::Source::Document, dirty.ticket).error.empty());
    auto edits = list(vim::Source::Edits, dirty.ticket);
    assert(!edits.items.empty() && edits.items.front().line == 2 &&
           edits.items.front().text.ends_with("marker"));
    assert(select(edits.items.front(), dirty.ticket) == "moved");
    assert(until([&] { return vim::navigation_state(vte).line == 2; }));
    vte_terminal_feed_child(vte, "ugg0", -1);
    at(1, 1);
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
    GWeakRef status_ref;
    g_weak_ref_init(&status_ref, status_label);
    g_object_set_data(G_OBJECT(term->vte), "vim-status", &status_ref);
    navigation(term->vte, dir);
    assert(until(active));
    Ink styled;
    unsigned before = 0;
    assert(until([&] {
        styled = {};
        before = painted(view, &styled);
        return styled.left && styled.tail;
    }));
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
                 << last.nested << " · menu, selection, thumb at " << last.menu_y << " " << last.chosen_y
                 << " " << last.thumb_y << "\n"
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
    send(":hi FloatOne guibg=#428a91 | hi FloatTwo guibg=#6c4172 | hi Pmenu guibg=#23494a"
         " | hi PmenuSel guibg=#961635\r");
    expect(":let g:panel = popup_create('help 中文', {'line': 5, 'col': 4, 'highlight': 'FloatOne'})\r",
           [=](Ink i) { return native_splits(i) && i.popup > 3 * cell; });
    assert(until([&] { return !vim::navigation_state(term->vte).ticket; }));
    expect(":let g:top = popup_create('new layer', {'line': 5, 'col': 4, 'highlight': 'FloatTwo',"
           " 'zindex': 120})\r",
           [=](Ink i) { return i.over > 3 * cell && !i.popup; });
    expect(":call popup_hide(g:top)\r", [](Ink i) { return i.popup && !i.over; });
    expect(":call popup_show(g:top)\r", [](Ink i) { return i.over && !i.popup; });
    expect(":call popup_clear()\r", [=](Ink i) { return native_splits(i) && !i.over && !i.popup; });
    send(":set completeopt=menuone,noselect\r"
         ":inoremap <C-L> <Cmd>call complete(col('.'), ['alpha', 'bravo'])<CR>\r");
    // Anchor two small windows on different completion rows. The menu
    // must cover the low one, but remain behind the high one.
    expect(":call popup_create('low', {'line': 2, 'col': 9, 'zindex': 50, 'highlight': 'FloatOne'})\r"
           ":call popup_create('high', {'line': 3, 'col': 9, 'zindex': 120, 'highlight': 'FloatTwo'})\r",
           [](Ink i) { return i.popup && i.over; });
    expect("gg0A\014",
           [=](Ink i) { return i.menu > 4 * cell && !i.chosen && i.right && i.left && !i.popup && i.over; });
    expect("\016", [=](Ink i) { return i.menu && i.chosen > 4 * cell; });
    expect("\005\033", [=](Ink i) { return native_splits(i) && !i.menu && !i.chosen && i.popup && i.over; });
    send(":call popup_create('border', {'border': []})\r");
    assert(until([&] { return !gtk_widget_get_visible(view); }));
    expect(":call popup_clear()\r", native_splits);

    // Exercise completion in the actual Vim process. Compare native pixels with
    // the text Vim committed (or kept on cancel), independently of our renderer.
    auto cleared = [](Ink i) { return !i.menu && !i.chosen && !i.track && !i.thumb; };
    auto wrote = [&](const char *name, const char *expected) {
        assert(until([&] {
            string text;
            return getline(ifstream(dir + "/" + name), text) && text == expected;
        }));
    };
    send(":only!\r:enew!\r:set completeopt=menuone,noinsert,noselect pumheight=5 pumwidth=22\r"
         ":hi PmenuSbar guibg=#223344 | hi PmenuThumb guibg=#facade\r"
         ":inoremap <C-L> <Cmd>call complete(col('.'), map(range(1,20), "
         "{_,i -> {'word':'alpha'..i, 'kind':'f', 'menu':'函数'}}))<CR>\r");
    const int row = int(vte_terminal_get_char_height(term->vte));
    expect("i\014", [=](Ink i) {
        return i.menu && !i.chosen && i.track >= 3 * cell && i.thumb && i.thumb_y == i.menu_y;
    });
    assert(until([&] { return !vim::navigation_state(term->vte).ticket; }));
    expect(string(20, '\016').c_str(), [=](Ink i) {
        return i.menu && i.track && i.thumb && i.chosen && i.thumb_y == i.menu_y + 4 * row &&
               i.chosen_y == i.thumb_y;
    });
    // Cycling to no selection does not imply that the first page is visible.
    expect("\016", [=](Ink i) {
        return i.menu && i.track && i.thumb && !i.chosen && i.thumb_y == i.menu_y + 4 * row;
    });
    expect("\020\031\033:call writefile([getline(1)], 'accept.txt')\r", cleared);
    wrote("accept.txt", "alpha20");

    send(":enew!\r:autocmd CompleteChanged * ++once call writefile([string(has_key("
         "complete_info(['items','matches']).items[0], 'match'))], 'fields.txt')\r"
         ":inoremap <C-L> <Cmd>call complete(col('.'), ['ignore', 'test', 'text'])<CR>\r");
    expect("i\014", [=](Ink i) { return i.menu > 30 * cell && !i.chosen; });
    // 'ignore' is hidden. The original index of 'test' is 1, but it must
    // be the first selected row. Early Vim 9.1 omits the match flag.
    int has_match = -1;
    assert(ifstream(dir + "/fields.txt") >> has_match);
    if (has_match)
        expect("te\016",
               [=](Ink i) { return i.menu && i.chosen > 5 * cell && i.chosen_y < i.menu_y && !i.thumb; });
    else {
        send("te\016");
        assert(until([&] { return !gtk_widget_get_visible(view); }));
    }
    expect("\005\033:call writefile([getline(1)], 'cancel.txt')\r", cleared);
    wrote("cancel.txt", "te");

    // Identical pages cannot be disambiguated. Wait for the actual menu
    // in VTE so command-line fallback alone cannot satisfy the assertion.
    send(":enew!\r:inoremap <C-L> <Cmd>call complete(col('.'), "
         "repeat([{'word':'same_item', 'dup':1}], 12))<CR>\ri\014");
    assert(until([&] {
        auto text = term->text();
        auto first = text.find("same_item");
        return !gtk_widget_get_visible(view) && first != string::npos &&
               text.find("same_item", first + 1) != string::npos;
    }));
    expect("\005\033", cleared);
    language(term->vte, GTK_MENU_BUTTON(code), dir);
    // Full-screen redraw after growing beyond the initial PTY size must
    // keep the first line visible in VTE, even under native rendering.
    auto old_rows = vte_terminal_get_row_count(term->vte);
    gtk_window_set_default_size(window, 820, 710);
    assert(until([&] { return vte_terminal_get_row_count(term->vte) > old_rows; }));
    send(":only!\r:enew!\r:setlocal number\r:call setline(1, map(range(1, 80), '\"item_\" .. v:val'))\r"
         "gg02l:redraw!\r");
    assert(until([&] {
        g_autofree char *screen = vte_terminal_get_text_format(term->vte, VTE_FORMAT_TEXT);
        return screen && string_view(screen).starts_with("  1 item_1\n") &&
               string_view(gtk_label_get_text(GTK_LABEL(status_label))).ends_with("1:3");
    }));
    g_object_set_data(G_OBJECT(term->vte), "vim-status", nullptr);
    g_weak_ref_clear(&status_ref);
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
    shortcuts();
    mapped();
}
