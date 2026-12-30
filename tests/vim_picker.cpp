#include "vim_picker.hpp"
#include "project_search.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <git2.h>
#include <sys/stat.h>
#include <utility>

namespace {
using namespace std;
using namespace temper;
using namespace vim;
namespace fs = std::filesystem;

void wire(const string &root) {
    auto preview = decode_peek(2, "1 1 2 0:7:例子:2:x\t");
    assert(preview.error.empty() && preview.first == 1 && preview.line == 2 && preview.modified);
    assert((preview.lines == vector<string>{"", "例子:", "x\t"}));
    assert(decode_peek(80, "0 76 80 0:0:0:0:0:").error.empty());
    for (auto bad :
         {"", "0 1 2 ", "1 1 3 0:0:0:", "0 2 2 1:X", "0 1 2 1:x", "1 1 2 0:1:\xff", "0 1 2 0:9:short",
          "2 1 2 0:1:x", "0 1 2 0:1:\r", "1 1 2 0:3:\u202e", "0 1 2 0:0:0:0:0:0:0:", "0 1 2 0:0:extra"})
        assert(!decode_peek(2, bad).error.empty());
    assert(!decode_peek(1, "0 1 1 1:\0"s).error.empty());
    assert(!decode_peek(1, "0 1 1 4097:" + string(4097, 'x')).error.empty());
    const string file = root + "/例子.txt";
    ofstream(file) << "first\nsecond\n";
    fs::create_symlink(file, root + "/alias");
    fs::create_directory_symlink(root, root + "/sub");
    assert(!mkfifo((root + "/fifo").c_str(), 0600));
    string repeated = "0";
    for (int i = 0; i < 500; ++i)
        repeated += "\t2\t4\t" + file + "\t";
    auto full = decode_choices(51, repeated);
    assert(full.error.empty() && full.items.size() == 500 && full.items.back().slot == 500);
    assert(!decode_choices(51, repeated + "\t1\t1\t" + file + "\ttail").error.empty());
    for (string bad : {"", "t", "0t", "1\t", "0\t1\t1", "0\t-1\t1\t/ok\t", "0\t2\t2\t/ok",
                       "1\t5\t2\t/x\tvalue\ttail", "0\t1\t0\t/ok\t", "0\t2147483648\t1\t/ok\t"})
        assert(!decode_choices(7, bad).error.empty());
    assert(!decode_choices(0, "0").error.empty());
    assert(!decode_choices(1, "1" + string(256 * 1024, '\t')).error.empty());
    string data = "1";
    auto add = [&](const string &name, const string &detail = "") {
        data += "\t22\t4\t" + name + "\t" + detail;
    };
    add(root + "/alias");
    add(root + "/sub/例子.txt");
    add(root + "/fifo");
    add(root + "/../bad");
    add(root + "/missing");
    add(root);
    add("/etc/hosts");
    add(file, "bad\nrow");
    add(file, "bad\xff");
    add(file, "trick\u202e");
    add(file, "E  Compiler error · 17");
    add(file, "W  warning · Straße");
    auto parsed = decode_choices(9, data);
    project_only(root, parsed);
    assert(parsed.capped && parsed.error.empty() && parsed.items.size() == 2 && parsed.skipped == 10);
    assert(parsed.items.front().slot == 11 && parsed.items.back().slot == 12);
    assert(parsed.items.front().line == 22 && parsed.items.front().column == 4);
    assert(parsed.items.front().snapshot == 9 && parsed.items.front().path == file);
    assert(filter_choices(parsed, root, " 例子   eRRor :22:4 ") == vector<size_t>{0});
    assert(filter_choices(parsed, root, "STRASSE W") == vector<size_t>{1});
    assert(filter_choices(parsed, root, "no such word").empty());
    assert(filter_choices(parsed, root, root).empty());
    assert(filter_choices(parsed, root, " ").size() == 2);
    assert(source('&') == Source::Quickfix && source('~') == Source::Windows &&
           source('%') == Source::Buffers);
    assert(source('\'') == Source::Recent && source(',') == Source::Edits && source('=') == Source::Problems);
    assert(source('@') == Source::Document && source('#') == Source::Workspace);
    assert(source('[') == Source::FileIssues && source('.') == Source::None);
}

GtkWidget *find(GtkWidget *parent, GType type, string_view target = {}) {
    if (g_type_is_a(G_OBJECT_TYPE(parent), type)) {
        auto *label = GTK_IS_LABEL(parent)    ? gtk_label_get_text(GTK_LABEL(parent))
                      : GTK_IS_BUTTON(parent) ? gtk_button_get_label(GTK_BUTTON(parent))
                                              : nullptr;
        if (target.empty() || (label && string_view(label).find(target) != string_view::npos))
            return parent;
    }
    for (auto *p = gtk_widget_get_first_child(parent); p; p = gtk_widget_get_next_sibling(p))
        if (auto *hit = find(p, type, target))
            return hit;
    return nullptr;
}

void controls(const string &root) {
    using namespace project_search;
    vector<Source> sources;
    vector<Target> selected;
    function<void(Choices)> supply;
    Picker api{[&](Source s, function<void(Choices)> respond) {
                   sources.push_back(s);
                   supply = std::move(respond);
               },
               [&](const Target &t) {
                   selected.push_back(t);
                   return true;
               }};
    api.shortcuts = {{"Save all buffers", "vim_save_all", "F7", "Custom"},
                     {"Close buffer", "vim_close_buffer", "", "Disabled"}};
    optional<Match> opened;
    auto start = [&] {
        return GTK_WIDGET(picker(
            nullptr, root, false,
            [&](const Match &m) {
                opened = m;
                return true;
            },
            {}, {}, api));
    };
    auto *window = start();
    auto *entry = GTK_EDITABLE(find(window, GTK_TYPE_ENTRY));
    auto *list = GTK_LIST_BOX(find(window, GTK_TYPE_LIST_BOX));
    auto *refresh = find(window, GTK_TYPE_BUTTON, "Refresh");
    auto wait = [&](string_view title) {
        auto end = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
        while (!find(window, GTK_TYPE_LABEL, title)) {
            assert(g_get_monotonic_time() < end);
            g_main_context_iteration(nullptr, false);
            g_usleep(1000);
        }
    };
    auto type = [&](const char *value) { gtk_editable_set_text(entry, value); };
    auto click = [](GtkWidget *button) {
        assert(button);
        g_signal_emit_by_name(button, "clicked");
    };
    auto enter = [&] { g_signal_emit_by_name(entry, "activate"); };
    auto respond = [&](Choices results) { exchange(supply, {})(std::move(results)); };
    type("?save");
    assert(find(window, GTK_TYPE_BUTTON, "Save all buffers    F7"));
    enter();
    assert(find(window, GTK_TYPE_LABEL, "[keybindings]  vim_save_all"));
    type("?disabled");
    assert(find(window, GTK_TYPE_BUTTON, "Close buffer") && !find(window, GTK_TYPE_BUTTON, "Save all"));
    enter();
    assert(!opened && selected.empty());
    type("&old");
    type("%");
    type("~");
    assert(sources == vector{Source::Quickfix});
    enter();
    assert(selected.empty() && !opened);
    respond({{}, "Stale error"});
    assert(sources.size() == 2 && sources.back() == Source::Windows);
    respond({{{root + "/例子.txt", "Tab 2", 1, 1, 7, 9}}});
    wait("Windows · 1 of 1");
    assert(!find(window, GTK_TYPE_LABEL, "Stale error"));
    auto *old = find(window, GTK_TYPE_BUTTON, "Tab 2");
    assert(old);
    g_object_ref(old);
    type("&");
    assert(sources.back() == Source::Quickfix);
    Choices rows;
    for (int i = 1; i <= 12; ++i)
        rows.items.push_back({root + "/例子.txt", "Error " + to_string(i), i, 1, 25, unsigned(i)});
    int pos = 1;
    gtk_editable_insert_text(entry, "err", 3, &pos);
    respond(rows);
    wait("Quickfix · 8 of 12");
    assert(gtk_list_box_get_row_at_index(list, 7) && !gtk_list_box_get_row_at_index(list, 8));
    click(old);
    g_object_unref(old);
    assert(selected.empty() && sources.size() == 3);
    click(refresh);
    assert(!gtk_list_box_get_row_at_index(list, 0) && sources.size() == 4);
    enter();
    assert(selected.empty());
    respond(rows);
    wait("Quickfix · 8 of 12");
    pos = 4;
    gtk_editable_insert_text(entry, " 12", 3, &pos);
    assert(sources.size() == 4 && !gtk_list_box_get_row_at_index(list, 1));
    enter();
    assert(selected.size() == 1 && selected[0].slot == 12 && selected[0].snapshot == 25);
    assert(!opened);

    window = start();
    entry = GTK_EDITABLE(find(window, GTK_TYPE_ENTRY));
    type("[error");
    gtk_window_destroy(GTK_WINDOW(window));
    respond(rows);
    assert(selected.size() == 1 && !opened);

    assert(git_libgit2_init() >= 0);
    git_repository *repo = nullptr;
    assert(!git_repository_init(&repo, root.c_str(), false));
    git_repository_free(repo);
    git_libgit2_shutdown();

    // The short [ prefix can already have a Vim request in flight.
    // An old quickfix reply must not replace the requested hunk list.
    window = start();
    entry = GTK_EDITABLE(find(window, GTK_TYPE_ENTRY));
    type("[g");
    assert(sources.back() == Source::FileIssues);
    type("[git");
    respond(rows);
    assert(sources.back() == Source::GitHunks);
    auto current = [&](const char *body) {
        g_autofree auto *digest = g_compute_checksum_for_string(G_CHECKSUM_SHA256, body, -1);
        respond({{{root + "/例子.txt", digest, 1, 1, 9, 1}}});
    };
    current("first\nsecond\n");
    wait("Git hunks · 1 of 1");
    assert(find(window, GTK_TYPE_LABEL, "Ctrl+D diff"));
    auto *refresh_hunks = find(window, GTK_TYPE_BUTTON, "Refresh");
    ofstream(root + "/例子.txt") << "updated file\n";
    enter();
    wait("file or HEAD changed");
    assert(!opened && selected.size() == 1);
    click(refresh_hunks);
    respond({{{root + "/alias", "", 1, 1, 9, 1}}});
    wait("Open a saved file");
    click(refresh_hunks);
    current("first\nsecond\n");
    wait("Vim and disk differ");
    enter();
    assert(!opened);
    click(refresh_hunks);
    current("updated file\n");
    wait("+updated file");
    int offset = 4;
    gtk_editable_insert_text(entry, " unknown", -1, &offset);
    wait("Git hunks · No matches");
    gtk_editable_delete_text(entry, 4, -1);
    wait("Git hunks · 1 of 1");
    enter();
    auto deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
    while (!opened) {
        assert(g_get_monotonic_time() < deadline);
        g_main_context_iteration(nullptr, false);
        g_usleep(1000);
    }
    assert(opened->path == root + "/例子.txt" && opened->line == 1 && opened->column == 1);
    opened.reset();

    ofstream(root + "/&literal") << "exact match\n";
    window = start();
    entry = GTK_EDITABLE(find(window, GTK_TYPE_ENTRY));
    type("./&literal");
    wait("1 of 1 files");
    enter();
    assert(opened && opened->path == root + "/&literal");
}
} // namespace

int main() {
    g_autofree char *tmp = g_dir_make_tmp("temper-vim-picker-XXXXXX", nullptr);
    assert(tmp);
    string root = fs::canonical(tmp).string();
    wire(root);
    if (gtk_init_check())
        controls(root);
    fs::remove_all(root);
}
