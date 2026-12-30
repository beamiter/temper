#include "excerpt_git_ui.hpp"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <git2.h>

using namespace std;
namespace fs = std::filesystem;
using temper::excerpt::review_git;

namespace {
constexpr auto relative = "sub dir/demo.cpp";

string save_commit(git_repository *repo, const char *author, const string &parent = {}) {
    git_index *index = nullptr;
    git_signature *who = nullptr;
    git_tree *tree = nullptr;
    git_commit *previous = nullptr;
    git_oid tree_id{}, output{};
    assert(!git_repository_index(&index, repo));
    assert(!git_index_add_bypath(index, relative));
    assert(!git_index_write(index));
    assert(!git_index_write_tree(&tree_id, index));
    assert(!git_tree_lookup(&tree, repo, &tree_id));
    assert(!git_signature_new(&who, author, "fixture@example.invalid", 1700000000, 0));
    if (!parent.empty()) {
        git_oid oid{};
        assert(!git_oid_fromstr(&oid, parent.c_str()));
        assert(!git_commit_lookup(&previous, repo, &oid));
    }
    assert(!git_commit_create_v(&output, repo, "HEAD", who, who, nullptr, "Example", tree, previous ? 1 : 0,
                                previous));
    git_commit_free(previous);
    git_signature_free(who);
    git_tree_free(tree);
    git_index_free(index);
    char hex[GIT_OID_HEXSZ + 1]{};
    return git_oid_tostr(hex, sizeof hex, &output);
}

GtkWidget *dialog(GtkWindow *parent) {
    auto *windows = gtk_window_get_toplevels();
    for (guint i = 0; i < g_list_model_get_n_items(windows); ++i) {
        g_autoptr(GtkWindow) w = GTK_WINDOW(g_list_model_get_item(windows, i));
        if (gtk_window_get_transient_for(w) == parent &&
            !g_strcmp0(gtk_window_get_title(w), "Git file review"))
            return GTK_WIDGET(w);
    }
    return nullptr;
}

GtkWidget *find(GtkWidget *w, const string &name) {
    if ((GTK_IS_BUTTON(w) && !g_strcmp0(gtk_button_get_label(GTK_BUTTON(w)), name.c_str())) ||
        (GTK_IS_LABEL(w) && !name.empty() && gtk_label_get_text(GTK_LABEL(w)) == name) ||
        (GTK_IS_TEXT_VIEW(w) && name.empty()))
        return w;
    for (auto *child = gtk_widget_get_first_child(w); child; child = gtk_widget_get_next_sibling(child))
        if (auto *result = find(child, name))
            return result;
    return nullptr;
}

void click(GtkWidget *w, const char *name) {
    auto *button = find(w, name);
    assert(button && gtk_widget_is_sensitive(button));
    g_signal_emit_by_name(button, "clicked");
}

string text(GtkWidget *w, bool full = true) {
    auto *view = GTK_TEXT_VIEW(find(w, {}));
    assert(view && !gtk_text_view_get_editable(view));
    auto *buffer = gtk_text_view_get_buffer(view);
    GtkTextIter begin, end;
    gtk_text_buffer_get_bounds(buffer, &begin, &end);
    g_autofree char *value = gtk_text_buffer_get_text(buffer, &begin, &end, full);
    return value;
}

template <class F> void wait_for(F done) {
    auto limit = g_get_monotonic_time() + 8 * G_USEC_PER_SEC;
    while (!done() && g_get_monotonic_time() < limit)
        if (!g_main_context_iteration(nullptr, false))
            g_usleep(1000);
    assert(done());
}
} // namespace

int main() {
    if (!gtk_init_check())
        return 0;
    g_autofree char *tmp = g_dir_make_tmp("temper-file-review-XXXXXX", nullptr);
    assert(tmp);
    fs::path base(tmp), root = base / "project", file = root / relative;
    assert(git_libgit2_init() > 0);
    for (auto level : {GIT_CONFIG_LEVEL_SYSTEM, GIT_CONFIG_LEVEL_GLOBAL, GIT_CONFIG_LEVEL_XDG})
        assert(!git_libgit2_opts(GIT_OPT_SET_SEARCH_PATH, level, tmp));
    git_repository_init_options options{};
    assert(!git_repository_init_options_init(&options, GIT_REPOSITORY_INIT_OPTIONS_VERSION));
    options.flags = GIT_REPOSITORY_INIT_MKPATH;
    options.initial_head = "main";
    git_repository *repo = nullptr;
    assert(!git_repository_init_ext(&repo, root.c_str(), &options));
    fs::create_directory(file.parent_path());
    string rest = "retained line\n3\n4\n5\n6\n7\n8\n9\n10\n";
    for (int i = 11; i <= 80; ++i)
        rest += to_string(i) + "\n";
    ofstream(file) << "committed line\n" << rest;
    auto first = save_commit(repo, "Ada");
    ofstream(file) << "disk version\n" << rest;

    auto *parent = GTK_WINDOW(gtk_window_new());
    review_git(parent, file, false);
    auto *w = dialog(parent);
    assert(w && find(w, file.string()) && find(w, "Read only"));
    wait_for([&] { return text(w).find("+disk version") != string::npos; });
    assert(find(w, "HEAD  " + first) && text(w).find("-committed line") != string::npos);
    click(w, "Blame");
    click(w, "Diff vs HEAD");
    click(w, "Blame");
    wait_for([&] { return text(w).find("Ada") != string::npos; });
    assert(text(w).find("disk version") == string::npos && text(w).find(first) != string::npos);
    assert(text(w, false).starts_with(" 1  " + first.substr(0, 10)));
    assert(text(w, false).find(first) == string::npos &&
           text(w, false).find("committed line") != string::npos);

    auto *view = GTK_TEXT_VIEW(find(w, {}));
    auto *vertical = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(view));
    wait_for([&] {
        return gtk_adjustment_get_page_size(vertical) > 0 &&
               gtk_adjustment_get_upper(vertical) > 2 * gtk_adjustment_get_page_size(vertical);
    });
    gtk_adjustment_set_value(vertical, gtk_adjustment_get_upper(vertical));
    assert(gtk_adjustment_get_value(vertical) > 0);
    auto second = save_commit(repo, "Grace", first);
    click(w, "Refresh");
    wait_for([&] { return text(w).find("Grace") != string::npos; });
    wait_for([&] {
        GdkRectangle visible{};
        gtk_text_view_get_visible_rect(view, &visible);
        return visible.y <= 0 && gtk_adjustment_get_value(vertical) == gtk_adjustment_get_lower(vertical);
    });
    assert(find(w, "HEAD  " + second) && text(w).find("Ada") != string::npos);
    click(w, "Diff vs HEAD");
    wait_for([&] { return find(w, "The file matches HEAD."); });
    assert(text(w).empty());

    // An unsafe replacement must clear the old result and allow a later refresh.
    fs::rename(file, base / "saved");
    fs::create_symlink(base / "saved", file);
    click(w, "Refresh");
    wait_for([&] { return find(w, "HEAD unavailable"); });
    assert(text(w).empty());
    fs::remove(file);
    fs::rename(base / "saved", file);
    ofstream(file) << "latest version\n" << rest;
    click(w, "Refresh");
    wait_for([&] { return text(w).find("+latest version") != string::npos; });

    // Destroying the preview while its read is running cannot update a later one.
    click(w, "Refresh");
    gtk_window_destroy(GTK_WINDOW(w));
    assert(!dialog(parent));
    review_git(parent, file, true);
    w = dialog(parent);
    assert(w);
    wait_for([&] { return text(w).find("Grace") != string::npos; });
    assert(text(w).find("latest version") == string::npos);
    gtk_window_destroy(parent);
    assert(!dialog(parent));
    git_repository_free(repo);
    git_libgit2_shutdown();
    fs::remove_all(base);
}
