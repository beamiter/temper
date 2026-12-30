#include "git_history.hpp"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <git2.h>
#include <string>

using namespace std;
using namespace temper::git_history;
namespace fs = std::filesystem;

namespace {
git_oid commit(git_repository *repo, const git_oid *parent, const char *author, int time, const char *message,
               const char *path, const char *content) {
    ofstream(fs::path(git_repository_workdir(repo)) / path) << content;
    git_index *index = nullptr;
    git_tree *tree = nullptr;
    git_signature *who = nullptr;
    git_commit *previous = nullptr;
    git_oid tree_id{}, output{};
    assert(!git_repository_index(&index, repo));
    assert(!git_index_add_bypath(index, path));
    assert(!git_index_write(index));
    assert(!git_index_write_tree(&tree_id, index));
    assert(!git_tree_lookup(&tree, repo, &tree_id));
    assert(!git_signature_new(&who, author, "fixture@example.invalid", 1700000000 + time, 0));
    if (parent)
        assert(!git_commit_lookup(&previous, repo, parent));
    assert(!git_commit_create_v(&output, repo, "HEAD", who, who, nullptr, message, tree, parent ? 1 : 0,
                                previous));
    git_commit_free(previous);
    git_signature_free(who);
    git_tree_free(tree);
    git_index_free(index);
    return output;
}

string prefix(const git_oid &id) {
    char text[9]{};
    return git_oid_tostr(text, sizeof text, &id);
}

GtkWidget *dialog(GtkWindow *parent) {
    auto *windows = gtk_window_get_toplevels();
    for (guint i = 0; i < g_list_model_get_n_items(windows); ++i) {
        g_autoptr(GtkWindow) w = GTK_WINDOW(g_list_model_get_item(windows, i));
        if (gtk_window_get_transient_for(w) == parent && !g_strcmp0(gtk_window_get_title(w), "Git history"))
            return GTK_WIDGET(w);
    }
    return nullptr;
}

GtkWidget *find(GtkWidget *w, GType type, const char *name = nullptr) {
    if (g_type_is_a(G_OBJECT_TYPE(w), type)) {
        if (!name)
            return w;
        auto *text = GTK_IS_ENTRY(w)    ? gtk_entry_get_placeholder_text(GTK_ENTRY(w))
                     : GTK_IS_BUTTON(w) ? gtk_button_get_label(GTK_BUTTON(w))
                                        : gtk_label_get_text(GTK_LABEL(w));
        if (!g_strcmp0(text, name))
            return w;
    }
    for (auto *child = gtk_widget_get_first_child(w); child; child = gtk_widget_get_next_sibling(child))
        if (auto *match = find(child, type, name))
            return match;
    return nullptr;
}

void click(GtkWidget *w, const char *name) {
    auto *button = find(w, GTK_TYPE_BUTTON, name);
    assert(button && gtk_widget_is_sensitive(button));
    g_signal_emit_by_name(button, "clicked");
}

template <class F> void wait_for(F ready) {
    auto until = g_get_monotonic_time() + 8 * G_USEC_PER_SEC;
    while (!ready() && g_get_monotonic_time() < until) {
        if (!g_main_context_iteration(nullptr, false))
            g_usleep(1000);
    }
    assert(ready());
}

string text(GtkWidget *w) {
    auto *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(find(w, GTK_TYPE_TEXT_VIEW)));
    GtkTextIter begin, end;
    gtk_text_buffer_get_bounds(buffer, &begin, &end);
    g_autofree char *contents = gtk_text_buffer_get_text(buffer, &begin, &end, true);
    return contents;
}
} // namespace

int main() {
    if (!gtk_init_check())
        return 0;
    g_autofree char *tmp = g_dir_make_tmp("temper-git-history-ui-XXXXXX", nullptr);
    assert(tmp);
    fs::path base(tmp), root = base / "project";
    assert(git_libgit2_init() > 0);
    for (auto level : {GIT_CONFIG_LEVEL_SYSTEM, GIT_CONFIG_LEVEL_GLOBAL, GIT_CONFIG_LEVEL_XDG})
        assert(!git_libgit2_opts(GIT_OPT_SET_SEARCH_PATH, level, tmp));
    git_repository_init_options options{};
    assert(!git_repository_init_options_init(&options, GIT_REPOSITORY_INIT_OPTIONS_VERSION));
    options.flags = GIT_REPOSITORY_INIT_MKPATH;
    options.initial_head = "main";
    git_repository *repo = nullptr;
    assert(!git_repository_init_ext(&repo, root.c_str(), &options));
    auto first = commit(repo, nullptr, "Ada", 1, "Seed application", "demo.cpp", "first line\nold line\n");
    auto second = commit(repo, &first, "Grace", 2, "Tune response", "demo.cpp", "first line\nsecond line\n");
    commit(repo, &second, "Lin", 3, "Update notes", "notes.txt", "New notes\n");
    git_repository_free(repo);

    auto *parent = GTK_WINDOW(gtk_window_new());
    show(parent, root);
    auto *w = dialog(parent);
    assert(w);
    auto *list = GTK_LIST_BOX(find(w, GTK_TYPE_LIST_BOX));
    auto *query = GTK_EDITABLE(find(w, GTK_TYPE_ENTRY, "Summary, author or commit ID"));
    auto *file = GTK_EDITABLE(find(w, GTK_TYPE_ENTRY, "Repository-relative file (optional)"));
    auto *blame = find(w, GTK_TYPE_BUTTON, "Blame");
    assert(list && query && file && blame);
    auto row = [&](int index) { return gtk_list_box_get_row_at_index(list, index); };
    wait_for([&] { return text(w).find("+New notes") != string::npos; });
    assert(row(2) && !row(3) && !gtk_widget_is_sensitive(blame));

    // A commit that did not edit the requested file can still show its line origins.
    gtk_editable_set_text(file, "demo.cpp");
    click(w, "Blame");
    wait_for([&] { return text(w).find("second line") != string::npos; });
    auto attributed = text(w);
    assert(attributed.find("Ada") != string::npos && attributed.find("Grace") != string::npos);
    assert(attributed.find(prefix(first)) != string::npos && attributed.find(prefix(second)) != string::npos);
    assert(row(2) && gtk_list_box_get_selected_row(list) == row(0));

    click(w, "Patch");
    click(w, "Search");
    wait_for([&] { return text(w).find("+second line") != string::npos; });
    assert(row(1) && !row(2));
    // Multiple pending reads must render only the last selected row.
    gtk_list_box_select_row(list, row(1));
    gtk_list_box_select_row(list, row(0));
    gtk_list_box_select_row(list, row(1));
    wait_for([&] { return text(w).find("+old line") != string::npos; });
    assert(text(w).find("second line") == string::npos);
    click(w, "Refresh");
    wait_for([&] { return text(w).find("+old line") != string::npos; });
    assert(row(1) && gtk_list_box_get_selected_row(list) == row(1));

    gtk_editable_set_text(query, "no such message");
    click(w, "Search");
    gtk_editable_set_text(query, "Grace");
    g_signal_emit_by_name(query, "activate");
    wait_for([&] { return text(w).find("+second line") != string::npos; });
    assert(row(0) && !row(1));
    gtk_editable_set_text(query, prefix(first).c_str());
    click(w, "Search");
    wait_for([&] { return text(w).find("+old line") != string::npos; });
    assert(row(0) && !row(1));
    gtk_editable_set_text(file, "../outside");
    g_signal_emit_by_name(file, "activate");
    wait_for([&] { return find(w, GTK_TYPE_LABEL, "History unavailable"); });
    assert(!row(0) && text(w).empty() && !gtk_widget_is_sensitive(blame));

    // Close with a read outstanding, then open a fresh window with preset filters.
    click(w, "Refresh");
    gtk_window_destroy(GTK_WINDOW(w));
    assert(!dialog(parent));
    show(parent, root, "Tune", "demo.cpp");
    w = dialog(parent);
    assert(w);
    wait_for([&] { return text(w).find("+second line") != string::npos; });
    list = GTK_LIST_BOX(find(w, GTK_TYPE_LIST_BOX));
    assert(row(0) && !row(1));
    gtk_window_destroy(parent);
    assert(!dialog(parent));
    git_libgit2_shutdown();
    fs::remove_all(base);
}
