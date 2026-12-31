#include "task_history.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <git2.h>
#include <iostream>

namespace {
using namespace std;
using namespace temper;
namespace history = temper::task_history;
namespace fs = std::filesystem;

void wait(auto ready) {
    auto deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
    while (!ready()) {
        assert(g_get_monotonic_time() < deadline);
        g_main_context_iteration(nullptr, false);
        g_usleep(1000);
    }
}

GtkWindow *dialog(GtkWindow *parent, string_view title) {
    GtkWindow *window = nullptr;
    auto *all = gtk_window_list_toplevels();
    for (auto *item = all; item; item = item->next) {
        auto *candidate = GTK_WINDOW(item->data);
        auto *name = gtk_window_get_title(candidate);
        if (gtk_window_get_transient_for(candidate) == parent && name && name == title)
            window = candidate;
    }
    g_list_free(all);
    return window;
}

GtkWidget *find(GtkWidget *w, GType type, string_view text = {}) {
    if (g_type_is_a(G_OBJECT_TYPE(w), type)) {
        if (text.empty())
            return w;
        if (GTK_IS_BUTTON(w) && gtk_button_get_label(GTK_BUTTON(w)) &&
            gtk_button_get_label(GTK_BUTTON(w)) == text)
            return w;
        if (GTK_IS_LABEL(w) && string_view(gtk_label_get_text(GTK_LABEL(w))).find(text) != string_view::npos)
            return w;
    }
    for (auto *p = gtk_widget_get_first_child(w); p; p = gtk_widget_get_next_sibling(p))
        if (auto *hit = find(p, type, text))
            return hit;
    return nullptr;
}
GtkWidget *button(GtkWindow *window, string_view title) {
    return find(GTK_WIDGET(window), GTK_TYPE_BUTTON, title);
}
bool says(GtkWindow *window, string_view text) {
    return find(GTK_WIDGET(window), GTK_TYPE_LABEL, text);
}
void click(GtkWindow *window, string_view title) {
    auto *w = button(window, title);
    assert(w && gtk_widget_is_sensitive(w));
    g_signal_emit_by_name(w, "clicked");
}
void loaded(GtkWindow *window, string_view title = "Refresh") {
    assert(window);
    wait([&] { return gtk_widget_is_sensitive(button(window, title)); });
}
string body(GtkWindow *window) {
    auto *view = GTK_TEXT_VIEW(find(GTK_WIDGET(window), GTK_TYPE_TEXT_VIEW));
    assert(view && !gtk_text_view_get_editable(view));
    auto *buf = gtk_text_view_get_buffer(view);
    GtkTextIter first, end;
    gtk_text_buffer_get_bounds(buf, &first, &end);
    g_autofree char *text = gtk_text_buffer_get_text(buf, &first, &end, true);
    return text;
}

void init_repo(const fs::path &root) {
    git_repository *repo{};
    assert(!git_repository_init(&repo, root.c_str(), false));
    ofstream(root / "main.txt") << "original\n";
    git_index *index{};
    git_oid id{};
    git_tree *tree{};
    git_signature *author{};
    assert(!git_repository_index(&index, repo));
    assert(!git_index_add_bypath(index, "main.txt"));
    assert(!git_index_write(index));
    assert(!git_index_write_tree(&id, index));
    assert(!git_tree_lookup(&tree, repo, &id));
    assert(!git_signature_new(&author, "Local", "local@example.invalid", 1700000000, 0));
    assert(!git_commit_create_v(&id, repo, "HEAD", author, author, nullptr, "Start", tree, 0));
    git_signature_free(author);
    git_tree_free(tree);
    git_index_free(index);
    git_repository_free(repo);
}

void check(GtkWindow *parent, const fs::path &root) {
    auto cwd = root.string();
    ofstream(root / "main.txt") << "changed\n";
    auto snapshot = task_diff::inspect(cwd);
    assert(snapshot.complete && !snapshot.fingerprint.empty());
    history::Record item;
    g_autofree char *id = g_uuid_string_random();
    item.id = id;
    item.name = "Local fixture";
    item.attempts = 1;
    item.check = TaskCheck::Passed;
    item.root = snapshot.root;
    item.base = snapshot.base;
    item.fingerprint = item.accepted = snapshot.fingerprint;
    item.directory_id = history::directory_id(cwd);
    int writes = 0;
    auto save = [&](history::Record r) {
        history::confirm(parent, cwd, std::move(r), [&](const auto &saved) {
            ++writes;
            item = saved;
        });
        auto *popup = dialog(parent, "Save task result");
        assert(popup && says(popup, "No commands") && says(popup, "reusable approvals"));
        auto text = body(popup);
        assert(text.find(snapshot.base) != string::npos && text.find(snapshot.fingerprint) != string::npos);
        assert(text.find("+changed") == string::npos);
        return popup;
    };
    click(save(item), "Cancel");
    assert(writes == 0 && history::list(cwd).empty());
    auto *popup = save(item);
    click(popup, "Save result");
    gtk_window_close(popup);
    assert(dialog(parent, "Save task result") == popup);
    wait([&] { return writes == 1; });
    assert(item.saved && history::list(cwd) == vector{item});
    auto stale = item;
    ++item.attempts;
    popup = save(item);
    assert(says(popup, "Replace only"));
    click(popup, "Save result");
    wait([&] { return writes == 2; });
    assert(item.saved != stale.saved && history::list(cwd) == vector{item});
    popup = save(stale);
    click(popup, "Save result");
    loaded(popup, "Save result");
    assert(writes == 2 && history::list(cwd) == vector{item});
    click(popup, "Cancel");

    history::browser(parent, cwd);
    auto *browser = dialog(parent, "Task history");
    loaded(browser);
    assert(says(browser, item.name) && !button(browser, "Validate") && !button(browser, "Start queue"));
    auto open_diff = [&] {
        click(browser, "Changes");
        wait([&] { return dialog(browser, "Task changes"); });
        auto *changes = dialog(browser, "Task changes");
        loaded(changes);
        assert(!button(changes, "Complete") && !button(changes, "Accept reviewed work"));
        assert(!button(changes, "Add captured diff to context") &&
               !find(GTK_WIDGET(changes), GTK_TYPE_CHECK_BUTTON));
        return changes;
    };
    auto *changes = open_diff();
    assert(says(changes, "Matches recorded review") && body(changes).find("+changed") != string::npos);
    ofstream(root / "main.txt") << "subsequent edit\n";
    click(changes, "Refresh");
    loaded(changes);
    assert(says(changes, "Changed since recorded review"));
    gtk_window_destroy(changes);

    click(browser, "Delete");
    popup = dialog(browser, "Delete task result");
    assert(popup && says(popup, item.name));
    click(popup, "Cancel");
    assert(history::list(cwd) == vector{item});
    // The visible record can become stale in another window.
    click(browser, "Delete");
    popup = dialog(browser, "Delete task result");
    ++item.attempts;
    item = history::save(cwd, item);
    click(popup, "Delete result");
    loaded(popup, "Delete result");
    assert(history::list(cwd) == vector{item});
    click(popup, "Cancel");
    click(browser, "Changes");
    loaded(browser);
    assert(says(browser, "changed or deleted") && !dialog(browser, "Task changes"));
    click(browser, "Delete");
    click(dialog(browser, "Delete task result"), "Delete result");
    wait([&] { return says(browser, "No saved results"); });
    assert(history::list(cwd).empty() && fs::exists(root / "main.txt"));

    auto plan = task_tree::plan(cwd);
    task_tree::create(plan);
    ofstream(fs::path(plan.path) / "main.txt") << "isolated change\n";
    history::Record isolated;
    g_autofree char *tree_id = g_uuid_string_random();
    isolated.id = tree_id;
    isolated.name = "Isolated fixture";
    isolated.directory_id = item.directory_id;
    isolated.isolated = true;
    isolated.root = plan.root;
    isolated.base = plan.base;
    isolated.branch = plan.branch;
    isolated.path = plan.path;
    isolated = history::save(cwd, isolated);
    click(browser, "Refresh");
    loaded(browser);
    changes = open_diff();
    auto text = body(changes);
    assert(text.find("+isolated change") != string::npos && text.find("subsequent edit") == string::npos);
    gtk_window_destroy(changes);
    // A historical path alone is never sufficient, even when the directory exists.
    assert(fs::remove(plan.path + ".base"));
    click(browser, "Changes");
    loaded(browser);
    assert(!button(browser, "Changes") && says(browser, "Changes unavailable") &&
           !dialog(browser, "Task changes"));

    // A nested repository changes the scope even when cwd itself survives.
    auto nested = root / "nested";
    fs::create_directory(nested);
    auto prior = item;
    prior.saved = 0;
    prior.directory_id = history::directory_id(nested);
    history::save(nested, prior);
    history::browser(browser, nested);
    auto *other = dialog(browser, "Task history");
    loaded(other);
    assert(button(other, "Changes"));
    init_repo(nested);
    click(other, "Changes");
    loaded(other);
    assert(!button(other, "Changes") && says(other, "repository has changed"));
    click(other, "Close");

    // Replacing the queue directory while the browser is open retires all actions.
    fs::rename(root, root.parent_path() / "moved");
    fs::create_directory(root);
    click(browser, "Refresh");
    loaded(browser);
    assert(!button(browser, "Delete") && says(browser, "directory changed"));
    click(browser, "Close");
    history::browser(parent, cwd);
    gtk_window_destroy(dialog(parent, "Task history"));
}
} // namespace

int main() {
    g_autofree char *tmp = g_dir_make_tmp("temper-history-ui-XXXXXX", nullptr);
    assert(tmp);
    auto home = fs::canonical(tmp);
    for (auto key : {"HOME", "XDG_CACHE_HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME"})
        g_setenv(key, home.c_str(), true);
    if (gtk_init_check()) {
        assert(git_libgit2_init() > 0);
        for (auto level : {GIT_CONFIG_LEVEL_SYSTEM, GIT_CONFIG_LEVEL_GLOBAL, GIT_CONFIG_LEVEL_XDG})
            assert(!git_libgit2_opts(GIT_OPT_SET_SEARCH_PATH, level, tmp));
        auto *window = GTK_WINDOW(gtk_window_new());
        gtk_window_present(window);
        auto root = home / "project";
        init_repo(root);
        check(window, root);
        gtk_window_destroy(window);
        git_libgit2_shutdown();
        cout << "PASS task history approval, stale result, read-only diffs and deletion\n";
    }
    fs::remove_all(home);
}
