#include "report.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <json-glib/json-glib.h>
#include <stdexcept>

namespace {
using namespace std;
using namespace temper;
namespace fs = std::filesystem;
void formats() {
    Block a{"echo \"项目\"",
            "line one\nAPI_KEY=hidden-1\n/path/project/data\nline four\n",
            "/path/project",
            1,
            1200,
            22,
            600};
    Block b{"tool --token hidden-2",
            "-----BEGIN PRIVATE KEY-----\nhidden-3\n-----END PRIVATE KEY-----\n",
            "/work",
            -1,
            3000,
            7,
            601};
    Selection rows{&a, &b};
    for (bool json : {false, true}) {
        auto clean = export_report(rows, json, ReportStyle::Redacted);
        assert(clean.find("hidden-") == string::npos && clean.find("/path/project") == string::npos);
        assert(clean.find("line one") != string::npos && clean.find("line four") != string::npos);
        assert(clean.find("[redacted]") != string::npos);
        auto raw = export_report(rows, json, ReportStyle::Original);
        assert(raw == selected_document(rows, json) && raw.find("hidden-3") != string::npos);
        auto summary = export_report(rows, json, ReportStyle::Commands);
        assert(summary.find("hidden-") == string::npos && summary.find("line one") == string::npos);
        assert(summary.find("/path/project") == string::npos && summary.find("项目") != string::npos);
        if (!json)
            continue;
        g_autoptr(JsonNode) node = json_from_string(summary.c_str(), nullptr);
        assert(node);
        auto *list = json_object_get_array_member(json_node_get_object(node), "records");
        assert(json_array_get_length(list) == 2);
        auto *first = json_array_get_object_element(list, 0);
        assert(json_object_get_size(first) == 2 && json_object_get_int_member(first, "exit_code") == 1);
        assert(string(json_object_get_string_member(first, "cmd")) == a.command);
        assert(json_object_get_null_member(json_array_get_object_element(list, 1), "exit_code"));
    }
    a.output = string(8 * 1024 * 1024 + 1, 'x');
    assert(export_report(rows, false, ReportStyle::Commands).size() < 1024);
    try {
        export_report(rows, true, ReportStyle::Redacted);
        assert(false);
    } catch (const length_error &) {
    }
}

void private_exports(const fs::path &folder) {
    vector<Block> blocks{{"first", "ordinary", "/a", 0, 1, 1, 1}, {"second", "private", "/b", 0, 2, 1, 2}};
    blocks.back().private_record = true;
    Selection mixed{&blocks[0], &blocks[1]};
    for (bool json : {false, true}) {
        for (auto style : {ReportStyle::Original, ReportStyle::Commands, ReportStyle::Redacted}) {
            try {
                export_report(mixed, json, style);
                assert(false);
            } catch (const invalid_argument &) {
            }
            assert(!export_report({&blocks[0]}, json, style).empty());
        }
        try {
            selected_document(mixed, json);
            assert(false);
        } catch (const invalid_argument &) {
        }
    }
    string notice;
    ReviewContext context{[&] { return &blocks; }, [](ReviewIds) {}, [](string) {},
                          [&](string text) { notice = std::move(text); }};
    for (bool tab : {false, true}) {
        context.private_tab = tab;
        blocks.back().private_record = !tab;
        for (int action : {review_markdown, review_json, review_session_markdown, review_session_json}) {
            bool session = action == review_session_markdown || action == review_session_json;
            notice.clear();
            // A whole-pane export must check even records outside the selected IDs.
            assert(!review(nullptr, context, session ? ReviewIds{1} : ReviewIds{1, 2}, action));
            assert(notice.find(tab ? "private tabs" : "only non-private records") != string::npos);
            if (session && !tab)
                assert(notice.find("pane") != string::npos);
        }
    }
    assert(!fs::exists(folder / "temper" / "exports"));
}

GtkWidget *find(GtkWidget *root, const string &target) {
    if (GTK_IS_BUTTON(root) && !g_strcmp0(gtk_button_get_label(GTK_BUTTON(root)), target.c_str()))
        return root;
    if (!g_strcmp0(gtk_widget_get_name(root), target.c_str()))
        return root;
    for (auto *w = gtk_widget_get_first_child(root); w; w = gtk_widget_get_next_sibling(w))
        if (auto *x = find(w, target))
            return x;
    return nullptr;
}
void private_review(const fs::path &folder) {
    auto *parent = GTK_WINDOW(gtk_window_new());
    gtk_window_present(parent);
    vector<Block> blocks{{"first", "one", "/a", 0, 1, 1, 1}, {"second", "two", "/b", 0, 2, 1, 2}};
    blocks.back().private_record = true;
    string pasted;
    ReviewContext context{[&] { return &blocks; }, [](ReviewIds) {},
                          [&](string command) { pasted = std::move(command); }, [](string) {}};
    auto *windows = gtk_window_get_toplevels();
    auto blocked = [&](GtkWidget *root) {
        auto count = g_list_model_get_n_items(windows);
        for (auto name : {"Preview export…", "Export Markdown", "Export JSON"}) {
            auto *button = find(root, name);
            assert(button && !gtk_widget_is_sensitive(button));
            g_signal_emit_by_name(button, "clicked");
        }
        assert(g_list_model_get_n_items(windows) == count);
        for (auto name : {"Copy commands", "Copy output"})
            assert(gtk_widget_is_sensitive(find(root, name)));
    };
    auto *mixed = review(parent, context, {1, 2});
    blocked(GTK_WIDGET(mixed));
    assert(gtk_widget_is_sensitive(find(GTK_WIDGET(mixed), "Compare 2 outputs")));
    gtk_window_destroy(mixed);

    context.private_tab = true;
    auto *tab = review(parent, context, {1});
    blocked(GTK_WIDGET(tab));
    g_signal_emit_by_name(find(GTK_WIDGET(tab), "Reinput"), "clicked");
    assert(pasted == "first");

    context.private_tab = false;
    auto *ordinary = review(parent, context, {1});
    g_autoptr(GtkWidget) save = GTK_WIDGET(g_object_ref(find(GTK_WIDGET(ordinary), "Export JSON")));
    assert(gtk_widget_is_sensitive(save));
    blocks.front().private_record = true;
    g_signal_emit_by_name(save, "clicked");
    blocked(GTK_WIDGET(ordinary));
    blocks.front().private_record = false;
    gtk_window_destroy(ordinary);
    // Keeping a widget alive after close must not revive its export authorization.
    g_signal_emit_by_name(save, "clicked");
    assert(!fs::exists(folder / "temper" / "exports"));
    gtk_window_destroy(parent);
}

void gui(const fs::path &folder) {
    auto *parent = GTK_WINDOW(gtk_window_new());
    gtk_window_present(parent);
    Block row{"ls", "sample\npassword=withheld\n", "/work", 0, 123, 2, 1};
    preview_report(parent, [&] { return Selection{&row}; });
    auto *windows = gtk_window_get_toplevels();
    GtkWidget *root = nullptr;
    for (unsigned i = 0; i < g_list_model_get_n_items(windows); ++i) {
        g_autoptr(GtkWindow) win = GTK_WINDOW(g_list_model_get_item(windows, i));
        if (gtk_window_get_transient_for(win) == parent)
            root = GTK_WIDGET(win);
    }
    assert(root);
    auto click = [&](const char *title) {
        auto *w = find(root, title);
        assert(w && gtk_widget_is_sensitive(w));
        g_signal_emit_by_name(w, "clicked");
    };
    auto preview = [&]() {
        auto *page = find(root, "temper-report-page");
        assert(page);
        return string(gtk_label_get_text(GTK_LABEL(page)));
    };
    assert(preview() == export_report({&row}, false, ReportStyle::Redacted));
    click("Original");
    assert(!gtk_widget_is_sensitive(find(root, "Copy report")) && preview().find("withheld") != string::npos);
    click("Commands");
    click("JSON");
    auto snapshot = export_report({&row}, true, ReportStyle::Commands);
    assert(preview() == snapshot);
    click("Save report");
    auto dir = folder / "temper" / "exports";
    auto file = *fs::directory_iterator(dir);
    ifstream in(file.path());
    auto data = string(istreambuf_iterator<char>(in), {});
    assert(data == snapshot && file.path().extension() == ".json");
    assert((file.status().permissions() & fs::perms::all) ==
           (fs::perms::owner_read | fs::perms::owner_write));
    row.command = "edited";
    g_signal_emit_by_name(find(root, "Save report"), "clicked");
    assert(distance(fs::directory_iterator(dir), fs::directory_iterator()) == 1);
    assert(preview().empty() && !gtk_widget_is_sensitive(find(root, "Save report")));
    row.output.clear();
    for (size_t i = 0; i < 6000; ++i)
        row.output += "正常输出\n";
    click("Redacted");
    auto first = preview();
    assert(g_utf8_validate(first.c_str(), first.size(), nullptr) && first.size() <= 65536);
    click("Next page");
    assert(first + preview() == export_report({&row}, true, ReportStyle::Redacted));
    assert(!gtk_widget_is_sensitive(find(root, "Next page")));
    click("Previous page");
    assert(preview() == first && !gtk_widget_is_sensitive(find(root, "Previous page")));
    row.private_record = true;
    click("Save report");
    assert(preview().empty() && !gtk_widget_is_sensitive(find(root, "Save report")));
    assert(distance(fs::directory_iterator(dir), fs::directory_iterator()) == 1);
    gtk_window_destroy(parent);
}
} // namespace
int main() {
    g_autofree char *dir = g_dir_make_tmp("temper-exports-XXXXXX", nullptr);
    assert(dir && g_setenv("XDG_DATA_HOME", dir, true));
    formats();
    private_exports(dir);
    if (gtk_init_check()) {
        private_review(dir);
        gui(dir);
    }
    fs::remove_all(dir);
}
