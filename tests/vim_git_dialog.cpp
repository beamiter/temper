#include "vim_git_ui.hpp"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <git2.h>
#include <gtk/gtk.h>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

using namespace std;
using temper::vim_git::compare_dialog;
namespace fs = filesystem;

namespace {
git_oid commit(git_repository *repo, const string &version, const git_oid *parent = nullptr) {
    git_index *index = nullptr;
    assert(!git_repository_index(&index, repo));
    for (auto path : {"alpha.txt", "beta.txt"}) {
        git_index_entry item{};
        item.path = path;
        item.mode = GIT_FILEMODE_BLOB;
        auto data = version + " " + path + "\n";
        assert(!git_index_add_from_buffer(index, &item, data.data(), data.size()));
    }
    git_oid tree_id{}, result{};
    git_tree *tree = nullptr;
    git_signature *author = nullptr;
    git_commit *previous = nullptr;
    assert(!git_index_write(index));
    assert(!git_index_write_tree(&tree_id, index));
    assert(!git_tree_lookup(&tree, repo, &tree_id));
    assert(!git_signature_new(&author, "Tester", "tester@example.invalid", 1700000000, 0));
    if (parent)
        assert(!git_commit_lookup(&previous, repo, parent));
    assert(!git_commit_create_v(&result, repo, "HEAD", author, author, nullptr, version.c_str(), tree,
                                parent ? 1 : 0, previous));
    git_commit_free(previous);
    git_tree_free(tree);
    git_signature_free(author);
    git_index_free(index);
    return result;
}

void point_branch(git_repository *repo, const git_oid &id) {
    git_reference *ref = nullptr;
    assert(!git_reference_create(&ref, repo, "refs/heads/baseline", &id, true, nullptr));
    git_reference_free(ref);
}

template <class F> void await(const char *description, F ready) {
    auto deadline = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
    while (!ready()) {
        if (g_get_monotonic_time() >= deadline) {
            cerr << "Timed out waiting for " << description << '\n';
            assert(false);
        }
        if (!g_main_context_iteration(nullptr, false))
            g_usleep(1000);
    }
}

bool label_contains(GtkWidget *w, const string &message) {
    if (GTK_IS_LABEL(w) && string_view(gtk_label_get_text(GTK_LABEL(w))).find(message) != string_view::npos)
        return true;
    for (auto *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c))
        if (label_contains(c, message))
            return true;
    return false;
}

struct Dialog {
    GtkWindow *window;
    GtkListBox *list{};
    GtkTextView *view{};
    GtkWidget *compare{}, *stop{};
    vector<GtkEditable *> entries;
    void collect(GtkWidget *w) {
        if (GTK_IS_ENTRY(w))
            entries.push_back(GTK_EDITABLE(w));
        if (GTK_IS_LIST_BOX(w))
            list = GTK_LIST_BOX(w);
        if (GTK_IS_TEXT_VIEW(w))
            view = GTK_TEXT_VIEW(w);
        if (GTK_IS_BUTTON(w)) {
            auto *label = gtk_button_get_label(GTK_BUTTON(w));
            if (!g_strcmp0(label, "Compare"))
                compare = w;
            if (!g_strcmp0(label, "Stop"))
                stop = w;
        }
        for (auto *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c))
            collect(c);
    }
    Dialog(GtkWindow *parent, const string &root, const string &ref)
        : window(compare_dialog(parent, root, ref)) {
        assert(window && gtk_window_get_transient_for(window) == parent);
        collect(GTK_WIDGET(window));
        assert(entries.size() >= 2 && list && view && compare && stop);
        assert(!gtk_text_view_get_editable(view));
    }
    string text() const {
        auto *buffer = gtk_text_view_get_buffer(view);
        GtkTextIter a, b;
        gtk_text_buffer_get_bounds(buffer, &a, &b);
        g_autofree char *value = gtk_text_buffer_get_text(buffer, &a, &b, true);
        return value;
    }
    GtkListBoxRow *row(int n) const {
        for (int i = 0; auto *r = gtk_list_box_get_row_at_index(list, i); ++i) {
            if (gtk_widget_get_visible(GTK_WIDGET(r)) && gtk_widget_get_child_visible(GTK_WIDGET(r)) &&
                n-- == 0)
                return r;
        }
        return nullptr;
    }
    void run() {
        assert(gtk_widget_is_sensitive(compare));
        g_signal_emit_by_name(compare, "clicked");
    }
    void select(int n) {
        assert(row(n));
        gtk_list_box_select_row(list, row(n));
    }
    void expect(const string &version, const string &path, int index = 0, int count = 2) {
        auto marker = "-" + version + " " + path;
        await(marker.c_str(), [&] {
            return row(index) && gtk_list_box_get_selected_row(list) == row(index) &&
                   text().find(marker) != string::npos && gtk_widget_is_sensitive(compare);
        });
        assert(row(count - 1) && !row(count) && text().find("+work " + path) != string::npos);
        assert(!gtk_text_view_get_editable(view));
    }
    void empty() {
        assert(!row(0) && !gtk_list_box_get_selected_row(list));
        assert(text().find("diff --git") == string::npos && text().find("+work ") == string::npos);
    }
};

void exercise(const fs::path &root) {
    git_repository_init_options options{};
    assert(!git_repository_init_options_init(&options, GIT_REPOSITORY_INIT_OPTIONS_VERSION));
    options.flags = GIT_REPOSITORY_INIT_MKPATH;
    options.initial_head = "main";
    git_repository *repo = nullptr;
    assert(!git_repository_init_ext(&repo, root.c_str(), &options));
    auto first = commit(repo, "base");
    auto second = commit(repo, "tip", &first);
    point_branch(repo, first);
    for (auto name : {"alpha.txt", "beta.txt"})
        ofstream(root / name) << "work " << name << '\n';
    auto *parent = GTK_WINDOW(gtk_window_new());
    Dialog a(parent, root, "baseline");
    a.expect("base", "alpha.txt");
    // A new preview within the same list must use the original commit.
    point_branch(repo, second);
    a.select(1);
    a.expect("base", "beta.txt", 1);
    assert(label_contains(GTK_WIDGET(a.window), string(git_oid_tostr_s(&first)).substr(0, 12)));
    gtk_editable_set_text(a.entries[1], "no-such-filename");
    a.empty();
    gtk_editable_set_text(a.entries[1], "alpha");
    a.expect("base", "alpha.txt", 0, 1);
    gtk_editable_set_text(a.entries[1], "");
    a.expect("base", "alpha.txt");
    a.run();
    a.expect("tip", "alpha.txt");
    assert(label_contains(GTK_WIDGET(a.window), string(git_oid_tostr_s(&second)).substr(0, 12)));
    // Editing must retire the previous list and any outstanding preview.
    a.select(1);
    gtk_editable_set_text(a.entries[0], "main~1");
    a.empty();
    g_signal_emit_by_name(a.entries[0], "activate");
    assert(gtk_widget_is_sensitive(a.stop));
    await("invalid revision rejected",
          [&] { return gtk_widget_is_sensitive(a.compare) && !gtk_widget_is_sensitive(a.stop); });
    a.empty();
    auto invalid = temper::vim_git::changes(root, "main~1");
    assert(!invalid.notice.empty() && label_contains(GTK_WIDGET(a.window), invalid.notice));
    auto hex = string(git_oid_tostr_s(&first));
    gtk_editable_set_text(a.entries[0], hex.c_str());
    a.empty();
    g_signal_emit_by_name(a.entries[0], "activate");
    a.expect("base", "alpha.txt");
    // Rapid navigation cannot deliver a stale selection over a newer one.
    a.select(1);
    a.select(0);
    a.select(1);
    a.expect("base", "beta.txt", 1);
    gtk_editable_set_text(a.entries[0], "main");
    a.run();
    assert(gtk_widget_is_sensitive(a.stop));
    g_signal_emit_by_name(a.stop, "clicked");
    await("comparison stopped",
          [&] { return gtk_widget_is_sensitive(a.compare) && !gtk_widget_is_sensitive(a.stop); });
    a.empty();
    a.run();
    gtk_window_destroy(a.window);
    // A fresh dialog defaults to HEAD. Do not let old completions reach it.
    Dialog b(parent, root, "");
    b.expect("tip", "alpha.txt");
    assert(string_view(gtk_editable_get_text(b.entries[0])) == "HEAD");
    b.select(1);
    gtk_window_destroy(b.window);
    Dialog c(parent, root, hex);
    c.expect("base", "alpha.txt");
    gtk_window_destroy(parent);
    git_repository_free(repo);
}
} // namespace

int main() {
    if (!gtk_init_check()) {
        cout << "Use Xvfb for the Vim Git comparison dialog checks\n";
        return 0;
    }
    g_autofree char *home = g_dir_make_tmp("temper-vim-git-ui-XXXXXX", nullptr);
    assert(home);
    assert(git_libgit2_init() > 0);
    for (auto level : {GIT_CONFIG_LEVEL_SYSTEM, GIT_CONFIG_LEVEL_GLOBAL, GIT_CONFIG_LEVEL_XDG})
        assert(!git_libgit2_opts(GIT_OPT_SET_SEARCH_PATH, level, home));
    exercise(fs::path(home) / "repo");
    git_libgit2_shutdown();
    fs::remove_all(home);
    cout << "Vim Git comparison dialog checks passed\n";
}
