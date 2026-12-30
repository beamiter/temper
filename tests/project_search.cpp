#include "project_search.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <git2.h>
#include <sys/stat.h>

namespace {
using namespace temper::project_search;
using namespace std;
namespace fs = std::filesystem;

void search_files(const string &root) {
    fs::create_directories(root + "/src/sub");
    ofstream(root + "/src/a.rs") << "FoO\nfoo\nfoo_bar\nfoo foo\n猫foo\nÁRBOL\nα猫β\nfoo.\n";
    ofstream(root + "/src/sub/b.rs") << "foo\n";
    ofstream(root + "/hello, world.txt") << "Foo\n";
    ofstream(root + "/file.lock") << "foo\n";
    ofstream(root + "/.hidden") << "foo\n";
    ofstream(root + "/binary") << "foo" << '\0' << "foo\n";
    fs::create_symlink(root + "/src/a.rs", root + "/link");
    fs::create_directory_symlink(root + "/src", root + "/dir");
    assert(!mkfifo((root + "/fifo").c_str(), 0600));
    g_autoptr(GCancellable) cancel = g_cancellable_new();
    auto count = [&](string query, string glob = {}, Case mode = Case::Smart, bool regex = false,
                     bool whole = false) {
        auto r = scan(root, Options{query, mode, regex, whole, glob}, cancel);
        assert(r.error.empty() && !r.capped);
        return r.items.size();
    };
    assert(count("foo") == 9);
    assert(count("Foo") == 1);
    assert(count("Foo", "", Case::Ignore) == 9);
    assert(count("foo", "", Case::Match) == 7);
    assert(count("árbol") == 1 && count("Árbol") == 0);
    assert(count("foo", "*.rs", Case::Smart, false, true) == 5);
    assert(count("猫", "", Case::Smart, false, true) == 0);
    assert(count("foo.") == 1);
    assert(count("^foo$", "src/**", Case::Smart, true) == 3);
    assert(count("foo", "src/*.rs") == 6);
    assert(count("foo", "src/**/?.rs") == 7);
    assert(count("foo", "[ab].rs") == 7);
    assert(count("foo", "!*.lock") == 8);
    assert(count("foo", "!src/**") == 2);
    assert(count("foo", "hello, world.txt") == 1);
    assert(count("foo", "none") == 0);
    auto r = scan(root, Options{"foo", Case::Match, false, true, "src/a.rs"}, cancel);
    assert(r.items.size() == 3 && r.items[1].line == 4 && r.items[1].snippet == "foo foo");
    r = scan(root, Options{"foo", Case::Match, false, false, "src/a.rs"}, cancel);
    assert(r.items.size() == 5 && r.items[2].line == 4 && r.items[2].column == 1);
    assert(r.items[3].line == 5 && r.items[3].column == 4); // UTF-8 bytes after 猫
    r = scan(root, nullopt, cancel);
    assert(r.items.size() == 6 && r.items.front().path == root + "/.hidden" && !r.items.front().line &&
           !r.skipped);
    assert(!scan(root, Options{"(", Case::Smart, true, false, ""}, cancel).error.empty());
    assert(!scan(root, Options{"x", Case::Smart, false, false, "["}, cancel).error.empty());
    assert(!scan(root, nullopt, cancel, 0).error.empty());
    g_cancellable_cancel(cancel);
    assert(scan(root, nullopt, cancel).error == "Cancelled");
    g_cancellable_reset(cancel);

    ofstream(root + "/slow") << string(4096, 'a') << "!\n";
    r = scan(root, Options{"^(a+)+$", Case::Smart, true, false, "slow"}, cancel);
    assert(r.items.empty() && r.error.find("limit") != string::npos);
    ofstream(root + "/long") << string(40000, 'a') << "x\n";
    r = scan(root, Options{"x$", Case::Smart, true, false, "long"}, cancel);
    assert(r.items.empty() && r.skipped == 1);
    ofstream many(root + "/many");
    for (int i = 0; i < 501; ++i)
        many << "result\n";
    many.close();
    r = scan(root, Options{"result", Case::Smart, false, false, "many"}, cancel);
    assert(r.error.empty() && r.capped && r.items.size() == 500);
    assert(git_libgit2_init() >= 0);
    git_repository *repo = nullptr;
    assert(!git_repository_init(&repo, root.c_str(), false));
    git_repository_free(repo);
    git_libgit2_shutdown();
    ofstream(root + "/.gitignore") << "src/sub/\n";
    assert(count("foo", "*.rs") == 6);
    fs::create_directories(root + "/.github/workflows");
    ofstream(root + "/.github/workflows/build.yml") << "test";
    r = scan(root, nullopt, cancel);
    assert(r.error.empty());
    bool hidden = false;
    for (const auto &item : r.items) {
        if (item.path == root + "/.github/workflows/build.yml")
            hidden = true;
        assert(!item.path.starts_with(root + "/.git/"));
        assert(item.path != root + "/src/sub/b.rs" && item.path != root + "/link");
    }
    assert(hidden);
    r = scan(root + "/src", Options{"foo", Case::Smart, false, false, "*.rs"}, cancel);
    assert(r.items.size() == 6);
}

void selected_files(const string &root) {
    // The Git candidate list replaces traversal and ignore rules. An already
    // tracked file can still match a later .gitignore rule.
    g_autoptr(GCancellable) cancel = g_cancellable_new();
    const Options foo{"foo", Case::Smart, false, false, ""};
    const vector<string> paths{"src/sub/b.rs", ".hidden", "src/a.rs", "src/a.rs"};
    auto r = scan_files(root, paths, foo, cancel);
    assert(r.error.empty() && !r.capped && !r.skipped && r.items.size() == 8);
    assert(r.items.front().path == root + "/.hidden" && r.items.back().path == root + "/src/sub/b.rs");
    auto compare = [&](Options options) {
        auto direct = scan_files(root, {"src/a.rs"}, options, cancel);
        options.glob = "src/a.rs";
        auto all = scan(root, options, cancel);
        assert(direct.error.empty() && !direct.items.empty() && direct.items.size() == all.items.size());
        for (size_t i = 0; i < all.items.size(); ++i) {
            auto &a = direct.items[i], &b = all.items[i];
            assert(a.path == b.path && a.line == b.line && a.column == b.column && a.snippet == b.snippet);
        }
    };
    compare({"foo", Case::Match, false, false, "src/**/a.rs"});
    compare({"^foo", Case::Ignore, true, true, "*.rs"});
    assert(scan_files(root, paths, {"foo", Case::Smart, false, false, "!src"}, cancel).items.size() == 1);
    assert(scan_files(root, {}, foo, cancel).items.empty());
    assert(scan_files(root, {"many"}, {"result", Case::Smart, false, false, ""}, cancel).capped);
    assert(scan_files(root, {"long"}, {"x$", Case::Smart, true, false, ""}, cancel).skipped == 1);
    assert(!scan_files(root, {}, {"(", Case::Smart, true, false, ""}, cancel).error.empty());
    assert(!scan_files(root, {}, {"x", Case::Smart, false, false, "["}, cancel).error.empty());
    assert(scan_files(root, paths, foo, cancel, 0).error == "Time limit reached");
    g_cancellable_cancel(cancel);
    assert(scan_files(root, paths, foo, cancel).error == "Cancelled");

    fs::create_directories(root + "/.ci");
    ofstream(root + "/.ci/测试") << "first\r\n猫foo\tbar\u202e.\r\n";
    r = scan_files(root + "/", {".ci/测试"}, foo, nullptr);
    assert(r.items.size() == 1 && r.items[0].line == 2 && r.items[0].column == 4 &&
           r.items[0].snippet == "猫foo bar .");
    ofstream(root + "/.ci/bad\u202e") << "foo";
    ofstream(root + "/.ci/invalid") << "foo\xff";
    ofstream(root + "/.ci/large") << "foo" << string(256 * 1024, 'a');
    const vector<string> invalid{"",
                                 ".",
                                 "..",
                                 root + "/.hidden",
                                 "./.hidden",
                                 "src/../.hidden",
                                 "src//a.rs",
                                 "src/a.rs/",
                                 "src",
                                 "missing",
                                 "dir/a.rs",
                                 "link",
                                 "fifo",
                                 "binary",
                                 ".git/config",
                                 ".ci/bad\u202e",
                                 ".ci/invalid",
                                 ".ci/large",
                                 string(".hidden\0suffix", 14)};
    r = scan_files(root, invalid, foo, nullptr);
    assert(r.error.empty() && r.items.empty() && r.skipped == invalid.size());
    assert(!scan_files(root + "/dir", {"a.rs"}, foo, nullptr).error.empty());
    r = scan_files(root + "/src", {"../.hidden", "a.rs"}, foo, nullptr);
    assert(r.error.empty() && r.skipped == 1 && r.items.size() == 6);
    r = scan_files(root, vector<string>(12001, ".hidden"), foo, nullptr);
    assert(r.capped && r.items.size() == 1);
}

void locations(const string &root) {
    ofstream(root + "/src/示例.rs") << "中文\n";
    ofstream(root + "/src/notes:12") << "literal";
    ofstream(root + "/:12") << "literal";
    ofstream(root + "/>readme") << "literal";
    ofstream(root + "/$fix") << "literal";
    auto index = scan(root, nullopt, nullptr);
    auto q = quick_query(root, {}, ":8");
    assert(q && q->current() && q->line == 8 && q->column == 1);
    q = quick_query(root, index, ":12:4");
    assert(q && q->current() && q->line == 12 && q->column == 4);
    q = quick_query(root, index, "src/示例.rs:1:4");
    assert(q && q->exact && q->filter == "src/示例.rs" && q->line == 1 && q->column == 4);
    q = quick_query(root, index, "示rs:2147483647");
    assert(q && !q->exact && q->filter == "示rs" && q->line == 2147483647 && q->column == 1);
    q = quick_query(root, index, "src/notes:12");
    assert(q && q->exact && !q->line && q->filter == "src/notes:12");
    q = quick_query(root, index, "src/notes:12:9:3");
    assert(q && q->exact && q->line == 9 && q->column == 3 && q->filter == "src/notes:12");
    for (string path : {":12", ">readme", "$fix"}) {
        q = quick_query(root, index, "./" + path);
        assert(q && q->exact && q->filter == path && !q->line);
    }
    for (auto *bad : {":", "::", ":0", ":1:0", "a:", "a:1:", "a:1:2:3", "a:1:-2", "a:1x", ":2147483648"})
        assert(!quick_query(root, index, bad));
}

GtkWidget *find(GtkWidget *node, GType type, string_view text = {}) {
    if (g_type_is_a(G_OBJECT_TYPE(node), type)) {
        const char *name = GTK_IS_BUTTON(node)         ? gtk_button_get_label(GTK_BUTTON(node))
                           : GTK_IS_LABEL(node)        ? gtk_label_get_text(GTK_LABEL(node))
                           : GTK_IS_CHECK_BUTTON(node) ? gtk_check_button_get_label(GTK_CHECK_BUTTON(node))
                           : GTK_IS_ENTRY(node)        ? gtk_entry_get_placeholder_text(GTK_ENTRY(node))
                                                       : nullptr;
        if (text.empty() || (name && string_view(name).find(text) != string_view::npos))
            return node;
    }
    for (auto *child = gtk_widget_get_first_child(node); child; child = gtk_widget_get_next_sibling(child))
        if (auto *hit = find(child, type, text))
            return hit;
    return nullptr;
}

void controls(const string &root) {
    optional<Match> opened;
    auto jump = [&](const Match &f) {
        opened = f;
        return true;
    };
    unsigned published = 0;
    auto *window = GTK_WIDGET(picker(nullptr, root, true, jump, {}, [&](const vector<Match> &items) {
        assert(items.size() == 1 && items.front().line == 2 && items.front().column == 1);
        ++published;
    }));
    auto *text = find(window, GTK_TYPE_ENTRY, "Search text");
    auto *run = find(window, GTK_TYPE_BUTTON, "Search");
    auto *stop = find(window, GTK_TYPE_BUTTON, "Stop");
    auto *mode = find(window, GTK_TYPE_DROP_DOWN);
    auto *regex = find(window, GTK_TYPE_CHECK_BUTTON, "Regular expression");
    auto *word = find(window, GTK_TYPE_CHECK_BUTTON, "Match whole words");
    auto *glob = find(window, GTK_TYPE_ENTRY, "*.rs");
    assert(text && run && stop && mode && regex && word && glob);
    auto wait = [&] {
        auto end = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
        while (gtk_widget_get_sensitive(stop) && g_get_monotonic_time() < end) {
            g_main_context_iteration(nullptr, false);
            g_usleep(1000);
        }
        assert(!gtk_widget_get_sensitive(stop));
    };
    gtk_editable_set_text(GTK_EDITABLE(text), "^foo$");
    gtk_editable_set_text(GTK_EDITABLE(glob), "*.rs");
    gtk_drop_down_set_selected(GTK_DROP_DOWN(mode), 1);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(regex), true);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(word), true);
    assert(!gtk_widget_get_sensitive(stop));
    g_signal_emit_by_name(text, "activate");
    assert(gtk_widget_get_sensitive(stop));
    gtk_drop_down_set_selected(GTK_DROP_DOWN(mode), 2);
    wait();
    assert(find(window, GTK_TYPE_LABEL, "Match case · Regex · Whole words · Files: *.rs"));
    assert(find(window, GTK_TYPE_BUTTON, "src/a.rs:2") && !find(window, GTK_TYPE_BUTTON, "src/a.rs:1"));
    gtk_editable_set_text(GTK_EDITABLE(text), "(");
    g_signal_emit_by_name(run, "clicked");
    wait();
    assert(published == 1);
    assert(find(window, GTK_TYPE_LABEL, "Invalid regular expression"));
    assert(find(window, GTK_TYPE_BUTTON, "src/a.rs:2"));
    gtk_editable_set_text(GTK_EDITABLE(text), "missing");
    g_signal_emit_by_name(run, "clicked");
    g_signal_emit_by_name(stop, "clicked");
    assert(published == 1);
    assert(!gtk_widget_get_sensitive(stop) && find(window, GTK_TYPE_LABEL, "Search cancelled"));
    assert(find(window, GTK_TYPE_BUTTON, "src/a.rs:2"));
    g_signal_emit_by_name(run, "clicked");
    wait();
    assert(published == 1);
    assert(find(window, GTK_TYPE_LABEL, "No matches") && !find(window, GTK_TYPE_BUTTON, "src/a.rs:2"));
    g_signal_emit_by_name(run, "clicked");
    gtk_window_destroy(GTK_WINDOW(window));

    auto quick = [&](vector<Command> commands = {}) {
        window = GTK_WIDGET(picker(nullptr, root, false, jump, std::move(commands)));
        stop = find(window, GTK_TYPE_BUTTON, "Stop");
        text = find(window, GTK_TYPE_ENTRY, "Filter project");
        assert(stop && text);
        opened.reset();
    };
    quick();
    gtk_editable_set_text(GTK_EDITABLE(text), ":4:7");
    assert(gtk_widget_get_sensitive(stop));
    g_signal_emit_by_name(text, "activate");
    assert(opened && opened->path.empty() && opened->line == 4 && opened->column == 7);
    quick();
    wait();
    gtk_editable_set_text(GTK_EDITABLE(text), "SArs");
    auto *stale = find(window, GTK_TYPE_BUTTON, "src/a.rs");
    assert(stale);
    g_object_ref(stale);
    gtk_editable_set_text(GTK_EDITABLE(text), "示rs:1:");
    g_signal_emit_by_name(text, "activate");
    assert(!opened && find(window, GTK_TYPE_LABEL, "Invalid location"));
    gtk_editable_set_text(GTK_EDITABLE(text), "示rs:1:4");
    g_signal_emit_by_name(stale, "clicked");
    g_object_unref(stale);
    assert(!opened && find(window, GTK_TYPE_BUTTON, "src/示例.rs · line 1, byte column 4"));
    g_signal_emit_by_name(text, "activate");
    assert(opened && opened->path == root + "/src/示例.rs" && opened->line == 1 && opened->column == 4);
    quick();
    wait();
    gtk_editable_set_text(GTK_EDITABLE(text), "src/notes:12");
    g_signal_emit_by_name(text, "activate");
    assert(opened && opened->path == root + "/src/notes:12" && !opened->line && !opened->column);
    quick();
    wait();
    gtk_editable_set_text(GTK_EDITABLE(text), "./>readme");
    g_signal_emit_by_name(text, "activate");
    assert(opened && opened->path == root + "/>readme" && !opened->line);
    // An unregistered shortcut remains a literal filename.
    quick();
    wait();
    gtk_editable_set_text(GTK_EDITABLE(text), "$fix");
    g_signal_emit_by_name(text, "activate");
    assert(opened && opened->path == root + "/$fix");

    // The catalog is independent of the scanner. Changing Vim state while
    // reviewing an item must also make an already rendered command inert.
    int ran = 0;
    bool available = true;
    vector<string> queries;
    auto ready = [&] { return available; };
    vector<Command> commands{{"Git changes", "simplegit status", ready,
                              [&](const string &arg) {
                                  assert(arg.empty());
                                  ++ran;
                              }},
                             history_command(ready, [&](const string &query) { queries.push_back(query); })};
    quick(commands);
    gtk_editable_set_text(GTK_EDITABLE(text), ">simplegit");
    auto *previous = find(window, GTK_TYPE_BUTTON, "Git changes");
    assert(previous && gtk_widget_get_sensitive(stop) && find(window, GTK_TYPE_BUTTON, "Git history"));
    g_object_ref(previous);
    gtk_editable_set_text(GTK_EDITABLE(text), ">notacommand");
    g_signal_emit_by_name(previous, "clicked");
    g_object_unref(previous);
    g_signal_emit_by_name(text, "activate");
    assert(!ran && find(window, GTK_TYPE_LABEL, "No matching commands"));
    gtk_editable_set_text(GTK_EDITABLE(text), "> Git");
    available = false;
    g_signal_emit_by_name(text, "activate");
    assert(!ran && find(window, GTK_TYPE_LABEL, "Normal mode"));
    available = true;
    gtk_editable_set_text(GTK_EDITABLE(text), ">simplegit status");
    assert(find(window, GTK_TYPE_BUTTON, "Git changes") && !find(window, GTK_TYPE_BUTTON, "Git history"));
    gtk_editable_set_text(GTK_EDITABLE(text), ">simplegit");
    g_signal_emit_by_name(text, "activate");
    assert(ran == 1 && queries.empty());

    quick(commands);
    for (auto *query : {">log", ">blame", ">commits", ">Git history"}) {
        gtk_editable_set_text(GTK_EDITABLE(text), query);
        assert(find(window, GTK_TYPE_BUTTON, "Git history"));
    }
    g_signal_emit_by_name(text, "activate");
    assert(queries.size() == 1 && queries.back().empty() && !opened);

    quick(commands);
    gtk_editable_set_text(GTK_EDITABLE(text), "$");
    g_signal_emit_by_name(text, "activate");
    assert(queries.size() == 2 && queries.back().empty() && !opened);
    quick(commands);
    gtk_editable_set_text(GTK_EDITABLE(text), "$fix");
    auto *list = GTK_LIST_BOX(find(window, GTK_TYPE_LIST_BOX));
    auto *history = find(window, GTK_TYPE_BUTTON, "Git history");
    assert(history && find(history, GTK_TYPE_LABEL, "fix") && !gtk_list_box_get_row_at_index(list, 1));
    wait();
    assert(find(window, GTK_TYPE_BUTTON, "Git history") == history);
    available = false;
    g_signal_emit_by_name(text, "activate");
    assert(queries.size() == 2 && !opened && find(window, GTK_TYPE_LABEL, "Normal mode"));
    available = true;
    g_object_ref(history);
    const string literal = "FiX: 中文 $HOME | :q";
    gtk_editable_set_text(GTK_EDITABLE(text), ("$" + literal).c_str());
    g_signal_emit_by_name(history, "clicked");
    g_object_unref(history);
    assert(queries.size() == 2 && !opened);
    g_signal_emit_by_name(text, "activate");
    assert(queries.size() == 3 && queries.back() == literal && !opened);
    quick(commands);
    gtk_editable_set_text(GTK_EDITABLE(text), "$fix");
    assert(queries.size() == 3 && !opened);
    g_signal_emit_by_name(text, "activate");
    assert(queries.size() == 4 && queries.back() == "fix" && !opened);
    quick(commands);
    wait();
    gtk_editable_set_text(GTK_EDITABLE(text), "./$fix");
    g_signal_emit_by_name(text, "activate");
    assert(opened && opened->path == root + "/$fix" && queries.size() == 4 && ran == 1);
}
} // namespace

int main() {
    g_autofree char *tmp = g_dir_make_tmp("temper-search-XXXXXX", nullptr);
    assert(tmp);
    string root = fs::canonical(tmp).string();
    search_files(root);
    selected_files(root);
    locations(root);
    if (gtk_init_check())
        controls(root);
    assert(!mkfifo((root + "/src/.gitignore").c_str(), 0600));
    auto blocked = scan(root + "/src", Options{"foo", Case::Smart, false, false, ""}, nullptr);
    assert(blocked.error == "Cannot read Git ignore rules");
    auto skipped = scan(root, Options{"foo", Case::Smart, false, false, "*.rs"}, nullptr);
    assert(skipped.error.empty() && skipped.items.empty() && skipped.skipped == 1);
    fs::remove_all(root);
}
