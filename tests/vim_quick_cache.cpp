#include "project_search.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <git2.h>
#include <memory>

namespace {
using namespace std;
using namespace temper::project_search;
namespace fs = std::filesystem;

GtkWidget *find(GtkWidget *node, GType type, string_view label = {}) {
    if (g_type_is_a(G_OBJECT_TYPE(node), type)) {
        auto *text = GTK_IS_BUTTON(node)  ? gtk_button_get_label(GTK_BUTTON(node))
                     : GTK_IS_LABEL(node) ? gtk_label_get_text(GTK_LABEL(node))
                                          : nullptr;
        if (label.empty() || (text && string_view(text).starts_with(label)))
            return node;
    }
    for (auto *child = gtk_widget_get_first_child(node); child; child = gtk_widget_get_next_sibling(child))
        if (auto *found = find(child, type, label))
            return found;
    return nullptr;
}

void check(const string &root, const string &other) {
    git_repository *repo = nullptr;
    assert(!git_repository_init(&repo, root.c_str(), false));
    git_repository_free(repo);
    fs::create_directories(root + "/a/needle");
    fs::create_directory(root + "/z");
    for (int i = 0; i < 101; ++i)
        ofstream(root + "/a/needle/" + to_string(i)) << "directory match";
    ofstream(root + "/z/needle.cpp") << "filename match";
    ofstream(root + "/.gitignore") << "*.secret\n";
    ofstream(root + "/hidden.secret") << "ignored";
    fs::create_directory(other);
    ofstream(other + "/other.cpp") << "separate project";

    auto index = make_shared<FileIndex>();
    GtkWidget *window{}, *entry{};
    GtkListBox *list{};
    string opened;
    auto wait = [&] {
        auto *stop = find(window, GTK_TYPE_BUTTON, "Stop");
        assert(stop);
        auto deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
        while (gtk_widget_get_sensitive(stop) && g_get_monotonic_time() < deadline) {
            g_main_context_iteration(nullptr, false);
            g_usleep(1000);
        }
        assert(!gtk_widget_get_sensitive(stop));
    };
    auto quick = [&](const string &path) {
        auto jump = [&](const Match &file) {
            opened = file.path;
            return true;
        };
        window = GTK_WIDGET(picker(nullptr, path, false, jump, {}, {}, {}, {}, index));
        entry = find(window, GTK_TYPE_ENTRY);
        list = GTK_LIST_BOX(find(window, GTK_TYPE_LIST_BOX));
        assert(entry && list);
        wait();
    };
    auto filter = [&](const char *query) { gtk_editable_set_text(GTK_EDITABLE(entry), query); };
    auto row = [&](int i) { return gtk_list_box_get_row_at_index(list, i); };

    quick(root);
    assert(row(99) && !row(100));
    filter("needle");
    // The best match sorts after all 101 directory matches in the index.
    assert(row(99) && !row(100) && find(GTK_WIDGET(row(0)), GTK_TYPE_BUTTON, "z/needle.cpp"));
    filter("secret");
    assert(!row(0));
    gtk_window_destroy(GTK_WINDOW(window));

    ofstream(root + "/.late") << "created after indexing";
    quick(root);
    filter(".late");
    assert(!row(0));
    auto *refresh = find(window, GTK_TYPE_BUTTON, "Refresh");
    assert(refresh);
    g_signal_emit_by_name(refresh, "clicked");
    wait();
    assert(row(0) && !row(1) && find(window, GTK_TYPE_BUTTON, ".late"));
    gtk_window_destroy(GTK_WINDOW(window));

    // A stale cached filename cannot authorize opening a different file.
    fs::remove(root + "/.late");
    quick(root);
    filter(".late");
    assert(row(0));
    g_signal_emit_by_name(entry, "activate");
    assert(opened.empty() && find(window, GTK_TYPE_LABEL, "File unavailable"));
    fs::create_symlink(other + "/other.cpp", root + "/.late");
    g_signal_emit_by_name(entry, "activate");
    assert(opened.empty());
    gtk_window_destroy(GTK_WINDOW(window));

    quick(other);
    assert(row(0) && !row(1) && find(window, GTK_TYPE_BUTTON, "other.cpp"));
    g_signal_emit_by_name(entry, "activate");
    assert(opened == other + "/other.cpp");
}
} // namespace

int main() {
    g_autofree char *tmp = g_dir_make_tmp("temper-quick-XXXXXX", nullptr);
    assert(tmp);
    for (auto key : {"HOME", "XDG_CACHE_HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME"})
        g_setenv(key, tmp, true);
    if (gtk_init_check()) {
        auto base = fs::canonical(tmp).string();
        assert(git_libgit2_init() >= 0);
        check(base + "/project", base + "/other");
        git_libgit2_shutdown();
    }
    fs::remove_all(tmp);
}
