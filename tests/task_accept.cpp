#include "task_review.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <git2.h>
#include <iostream>

namespace {
using namespace std;
using namespace temper;
using namespace temper::task_review;
namespace fs = std::filesystem;

void commit(git_repository *repo) {
    git_index *index{};
    git_oid id{}, parent_id{};
    git_tree *tree{};
    git_signature *author{};
    git_commit *parent{};
    assert(!git_repository_index(&index, repo));
    assert(!git_index_write_tree(&id, index));
    assert(!git_tree_lookup(&tree, repo, &id));
    assert(!git_signature_new(&author, "Local", "local@example.invalid", 1700000000, 0));
    if (!git_reference_name_to_id(&parent_id, repo, "HEAD"))
        assert(!git_commit_lookup(&parent, repo, &parent_id));
    assert(!git_commit_create_v(&id, repo, "HEAD", author, author, nullptr, "Start", tree, parent ? 1 : 0,
                                parent));
    git_commit_free(parent);
    git_signature_free(author);
    git_tree_free(tree);
    git_index_free(index);
}

void wait(auto ready) {
    auto deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
    while (!ready()) {
        assert(g_get_monotonic_time() < deadline);
        g_main_context_iteration(nullptr, false);
        g_usleep(1000);
    }
}
GtkWidget *find(GtkWidget *w, GType type, string_view text = {}) {
    if (g_type_is_a(G_OBJECT_TYPE(w), type)) {
        auto *value = GTK_IS_BUTTON(w)  ? gtk_button_get_label(GTK_BUTTON(w))
                      : GTK_IS_LABEL(w) ? gtk_label_get_text(GTK_LABEL(w))
                                        : nullptr;
        if (text.empty() || (value && string_view(value).find(text) != string_view::npos))
            return w;
    }
    for (auto *child = gtk_widget_get_first_child(w); child; child = gtk_widget_get_next_sibling(child))
        if (auto *result = find(child, type, text))
            return result;
    return nullptr;
}
void click(GtkWidget *w) {
    g_signal_emit_by_name(w, "clicked");
}

struct Dialog {
    GtkWindow *window{};
    GtkWidget *refresh{}, *button{}, *ack{}, *add_diff{};
    GtkTextView *view{};
    Dialog(GtkWindow *parent, Workspace workspace, Evidence evidence, function<void(string)> accept = {},
           function<bool(const task_diff::Snapshot &)> capture = {}) {
        bool has_capture = bool(capture);
        changes(parent, "Fixture", std::move(workspace), evidence, std::move(accept), std::move(capture));
        auto *all = gtk_window_list_toplevels();
        for (auto *item = all; item; item = item->next) {
            auto *candidate = GTK_WINDOW(item->data);
            if (gtk_window_get_transient_for(candidate) == parent)
                window = candidate;
        }
        g_list_free(all);
        assert(window);
        auto *root = GTK_WIDGET(window);
        refresh = find(root, GTK_TYPE_BUTTON, "Refresh");
        add_diff = find(root, GTK_TYPE_BUTTON, "Add captured diff to context");
        assert(bool(add_diff) == has_capture);
        button = find(root, GTK_TYPE_BUTTON,
                      evidence.decision == Decision::Complete ? "Complete" : "Accept reviewed work");
        ack = find(root, GTK_TYPE_CHECK_BUTTON);
        view = GTK_TEXT_VIEW(find(root, GTK_TYPE_TEXT_VIEW));
        assert(view && !gtk_text_view_get_editable(view) && refresh);
        loaded();
    }
    void loaded() {
        wait([&] { return gtk_widget_get_sensitive(refresh); });
    }
    bool says(string_view text) const { return find(GTK_WIDGET(window), GTK_TYPE_LABEL, text); }
    void mark() {
        assert(ack && button && !gtk_widget_get_sensitive(button));
        wait([&] { return gtk_widget_get_sensitive(ack); });
        gtk_check_button_set_active(GTK_CHECK_BUTTON(ack), true);
        assert(gtk_widget_get_sensitive(button));
    }
    void submit() {
        click(button);
        assert(!gtk_widget_get_sensitive(ack) && !gtk_widget_get_sensitive(button) &&
               !gtk_widget_get_sensitive(refresh));
        click(button); // Even a queued duplicate click cannot replay the action.
    }
    void close() { gtk_window_destroy(window); }
};

void exercise(const fs::path &root, git_repository *repo) {
    auto parent = GTK_WINDOW(gtk_window_new());
    gtk_window_present(parent);
    auto base = task_diff::baseline(root);
    Workspace workspace{root, root, base.head, nullopt};
    auto file = root / "result";
    ofstream(file) << "draft\n";
    auto expected = inspect(workspace).fingerprint;
    assert(!expected.empty());
    Evidence passed{TaskCheck::Passed, expected, false, Decision::Complete};
    Evidence manual{TaskCheck::NotRun, {}, false, Decision::Accept};
    vector<string> records;
    auto record = [&](string value) { records.push_back(std::move(value)); };
    Dialog old(parent, workspace, passed);
    assert(!old.ack && !old.button);
    old.close();

    for (auto invalid : {Evidence{TaskCheck::Failed, expected, false, Decision::Complete},
                         Evidence{TaskCheck::Passed, expected, false, Decision::Accept},
                         Evidence{TaskCheck::Passed, expected, true, Decision::Complete},
                         Evidence{TaskCheck::Passed, "wrong", false, Decision::Complete},
                         Evidence{TaskCheck::NotRun, {}, false, Decision::Complete}}) {
        Dialog disabled(parent, workspace, invalid, record);
        assert(!gtk_widget_get_sensitive(disabled.ack) && !gtk_widget_get_sensitive(disabled.button));
        click(disabled.button);
        disabled.close();
    }
    // Context uses exactly the displayed raw snapshot, even after a disk edit.
    // A rejected capture is retryable. Neither action approves the task.
    auto original = inspect(workspace);
    unsigned attempts = 0;
    GtkWidget *capture_button = nullptr;
    Dialog context(parent, workspace, passed, record, [&](const task_diff::Snapshot &s) {
        assert(s.complete && s.fingerprint == original.fingerprint && s.patch == original.patch);
        assert(s.base == original.base && s.head == original.head && s.root == original.root);
        ++attempts;
        assert(!gtk_widget_get_sensitive(capture_button));
        click(capture_button); // Reentrant clicks cannot submit twice.
        return attempts == 2;
    });
    capture_button = context.add_diff;
    assert(gtk_widget_get_sensitive(capture_button));
    ofstream(file) << "later edit\n";
    click(capture_button);
    auto *error = find(GTK_WIDGET(context.window), GTK_TYPE_LABEL, "draft capacity");
    assert(attempts == 1 && error && gtk_widget_get_visible(error));
    assert(!gtk_check_button_get_active(GTK_CHECK_BUTTON(context.ack)));
    assert(gtk_widget_get_sensitive(capture_button));
    g_object_ref(context.window);
    click(capture_button);
    assert(attempts == 2 && records.empty() && !gtk_widget_get_visible(GTK_WIDGET(context.window)));
    g_object_unref(context.window);
    ofstream(file) << "draft\n";

    auto unexpected = [](const task_diff::Snapshot &) {
        assert(false);
        return false;
    };
    Dialog verified(parent, workspace, passed, record, unexpected);
    click(verified.button);
    assert(records.empty() && gtk_widget_get_sensitive(verified.refresh));
    verified.mark();
    click(verified.refresh);
    assert(!gtk_widget_get_sensitive(verified.add_diff));
    click(verified.add_diff);
    assert(!gtk_check_button_get_active(GTK_CHECK_BUTTON(verified.ack)));
    verified.loaded();
    verified.mark();
    verified.submit();
    assert(!gtk_widget_get_sensitive(verified.add_diff));
    click(verified.add_diff);
    assert(records.empty());
    wait([&] { return !records.empty(); });
    assert(records.size() == 1 && records.front() == expected);

    passed.accepted = expected;
    Dialog recorded(parent, workspace, passed, record);
    assert(!recorded.ack && !recorded.button && recorded.says("Matches recorded review"));
    ofstream(file) << "edited\n";
    click(recorded.refresh);
    recorded.loaded();
    assert(recorded.says("Changed since recorded review"));
    ofstream(file) << string("a\0b", 3);
    click(recorded.refresh);
    recorded.loaded();
    assert(recorded.says("Cannot confirm recorded review"));
    recorded.close();
    auto partial = inspect(workspace);
    assert(!partial.complete && !partial.patch.empty() && !partial.notice.empty());
    bool captured = false;
    Dialog binary(parent, workspace, manual, record, [&](const task_diff::Snapshot &s) {
        assert(!s.complete && s.fingerprint.empty() && s.patch == partial.patch &&
               s.notice == partial.notice);
        captured = true;
        return true;
    });
    assert(binary.says("omitted") && !gtk_widget_get_sensitive(binary.ack));
    assert(gtk_widget_get_sensitive(binary.add_diff));
    click(binary.add_diff);
    assert(captured && records.size() == 1);

    ofstream(file) << "ready\n";
    Dialog stale(parent, workspace, manual, record);
    stale.mark();
    {
        ofstream long_patch(file);
        for (int i = 0; i < 300; ++i)
            long_patch << "line " << i << "\n";
    }
    stale.submit();
    stale.loaded();
    assert(records.size() == 1 && stale.says("Review not recorded"));
    assert(!gtk_widget_get_sensitive(stale.ack));
    auto *scroll = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(stale.view));
    wait([&] { return gtk_adjustment_get_upper(scroll) > gtk_adjustment_get_page_size(scroll); });
    auto settle = g_get_monotonic_time() + 150000;
    wait([&] { return g_get_monotonic_time() >= settle; });
    assert(!gtk_widget_get_sensitive(stale.ack));
    wait([&] {
        gtk_adjustment_set_value(scroll, gtk_adjustment_get_upper(scroll));
        return gtk_widget_get_sensitive(stale.ack);
    });
    stale.mark();
    auto revised = inspect(workspace).fingerprint;
    stale.submit();
    wait([&] { return records.size() > 1; });
    assert(records.size() == 2 && records.back() == revised);

    ofstream(file) << "draft\n";
    passed.accepted.clear();
    Dialog head(parent, workspace, passed, record);
    head.mark();
    commit(repo); // Same tree, same patch, new HEAD.
    head.submit();
    head.loaded();
    assert(head.says("Changed since verification") && !gtk_widget_get_sensitive(head.ack));
    head.close();

    fs::remove(file);
    Dialog empty(parent, workspace, manual, record, unexpected);
    assert(!gtk_widget_get_sensitive(empty.add_diff));
    click(empty.add_diff);
    empty.mark();
    empty.submit();
    wait([&] { return records.size() > 2; });
    assert(records.size() == 3 && records.back() == inspect(workspace).fingerprint);

    Dialog closing(parent, workspace, manual, record);
    closing.mark();
    closing.submit();
    gtk_window_destroy(parent);
    auto finish = g_get_monotonic_time() + 200000;
    wait([&] { return g_get_monotonic_time() >= finish; });
    assert(records.size() == 3);
}
} // namespace

int main() {
    g_autofree char *tmp = g_dir_make_tmp("temper-review-XXXXXX", nullptr);
    assert(tmp);
    for (auto key : {"HOME", "XDG_CACHE_HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME"})
        g_setenv(key, tmp, true);
    if (gtk_init_check()) {
        assert(git_libgit2_init() >= 0);
        auto root = fs::canonical(tmp) / "work";
        git_repository *repo{};
        assert(!git_repository_init(&repo, root.c_str(), false));
        commit(repo);
        exercise(root, repo);
        git_repository_free(repo);
        git_libgit2_shutdown();
        cout << "PASS task review confirmation, stale snapshots, records and teardown\n";
    }
    fs::remove_all(tmp);
}
