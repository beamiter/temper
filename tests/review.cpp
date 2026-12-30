#include "review.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <json-glib/json-glib.h>
#include <stdexcept>
#include <string_view>

using namespace temper;
namespace {
using namespace std;
struct Inspector {
    vector<GtkWidget *> checks;
    GtkTextBuffer *buffer{};
    GtkWidget *compare{}, *select_all{}, *clear{}, *json{};

    explicit Inspector(GtkWindow *w) {
        assert(w);
        scan(GTK_WIDGET(w));
        assert(buffer && compare && select_all && clear && json);
    }
    void scan(GtkWidget *w) {
        if (GTK_IS_CHECK_BUTTON(w))
            checks.push_back(w);
        if (GTK_IS_TEXT_VIEW(w))
            buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(w));
        if (GTK_IS_BUTTON(w)) {
            const auto *text = gtk_button_get_label(GTK_BUTTON(w));
            string_view name = text ? text : "";
            if (name == "Compare 2 outputs")
                compare = w;
            else if (name == "Select all")
                select_all = w;
            else if (name == "Clear")
                clear = w;
            else if (name == "Export JSON")
                json = w;
        }
        for (auto *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c))
            scan(c);
    }
    string preview() {
        GtkTextIter a, b;
        gtk_text_buffer_get_bounds(buffer, &a, &b);
        g_autofree char *s = gtk_text_buffer_get_text(buffer, &a, &b, false);
        return s;
    }
    void pick(int n, bool value) { gtk_check_button_set_active(GTK_CHECK_BUTTON(checks.at(n)), value); }
};

void test_review() {
    g_autofree char *dir = g_dir_make_tmp("temper-review-XXXXXX", nullptr);
    assert(dir);
    g_setenv("XDG_DATA_HOME", dir, true);
    vector<Block> blocks;
    for (unsigned n = 1; n <= 260; ++n)
        blocks.push_back({"same command", "line " + to_string(n) + "\n", "/work", 0, 123, 10, n});
    auto ordered = resolve_selection(&blocks, {260, 1});
    assert(ordered.size() == 2 && ordered[0]->id == 1 && ordered[1]->id == 260);
    assert(resolve_selection(&blocks, {1, 1}).empty());
    assert(resolve_selection(&blocks, {1, 261}).empty());
    assert(resolve_selection(nullptr, {1}).empty());
    vector<Block> ambiguous{blocks.front(), blocks.front()};
    assert(resolve_selection(&ambiguous, {1}).empty());
    ReviewIds ids;
    string saved;
    bool present = true;
    ReviewContext source{[&] { return present ? &blocks : nullptr; },
                         [&](ReviewIds selected) { ids = std::move(selected); },
                         [](string) { assert(false); }, [&](string message) { saved = std::move(message); }};
    auto read = [&](int action) {
        saved.clear();
        assert(!review(nullptr, source, {260, 1}, action));
        assert(saved.starts_with("Saved " + string(dir) + "/temper/exports/"));
        ifstream input(saved.substr(6));
        assert(input);
        return string(istreambuf_iterator<char>(input), {});
    };
    auto md = read(review_markdown);
    assert(md.find("## Record #1") < md.find("## Record #260") && md.find("## Record #2\n") == string::npos);
    auto json = read(review_json);
    g_autoptr(JsonNode) root = json_from_string(json.c_str(), nullptr);
    auto *arr = json_object_get_array_member(json_node_get_object(root), "records");
    assert(json_array_get_length(arr) == 2);
    assert(json_object_get_int_member(json_array_get_object_element(arr, 0), "id") == 1);
    auto all = read(review_session_json);
    g_autoptr(JsonNode) session = json_from_string(all.c_str(), nullptr);
    assert(json_array_get_length(json_node_get_array(session)) == 260);
    assert(read(review_session_markdown).find("## Record #100") != string::npos);
    filesystem::remove_all(dir);
    if (!gtk_init_check())
        return;
    auto *parent = GTK_WINDOW(gtk_window_new());
    auto *w = review(parent, source, {1});
    Inspector a(w);
    assert(a.checks.size() == 257);
    a.pick(0, true);
    assert((ids == ReviewIds{1, 260}));
    gtk_window_destroy(w);
    w = review(parent, source, ids, review_compare);
    Inspector b(w);
    assert(b.preview().find("- line 1\n+ line 260") != string::npos);
    b.pick(0, false);
    assert(!gtk_widget_get_sensitive(b.compare));
    assert(b.preview().find("Before") == string::npos);
    b.pick(0, true);
    g_signal_emit_by_name(b.select_all, "clicked");
    assert((ids == ReviewIds{1, 260}));
    blocks.erase(blocks.begin());
    g_signal_emit_by_name(b.json, "clicked");
    assert(!gtk_widget_get_sensitive(b.json));
    assert(!filesystem::exists(dir));
    gtk_window_destroy(w);
    w = review(parent, source, ids, review_json);
    Inspector c(w);
    assert(!gtk_widget_get_sensitive(c.json));
    assert(c.preview().find("no longer available") != string::npos);
    c.pick(0, false);
    assert((ids == ReviewIds{260}) && gtk_widget_get_sensitive(c.json));
    g_signal_emit_by_name(c.clear, "clicked");
    assert(ids.empty());
    for (unsigned i = 1; i <= 65; ++i)
        c.pick(i, true);
    assert(ids.size() == 64);
    present = false;
    g_signal_emit_by_name(c.json, "clicked");
    assert(!gtk_widget_get_sensitive(c.json));
    assert(!filesystem::exists(dir));
    gtk_window_destroy(parent);
}
} // namespace

int main() {
    test_review();
    Block a{"ls", "same\nold\n", "/work", 0, 123, 100, 42};
    Block b{"ls", "same\nnew\n", "/work", 2, 150, 22, 44};
    const auto diff = compare_outputs(a, b);
    assert(diff.find("#42") < diff.find("#44"));
    assert(diff.find("- old\n+ new\n") != std::string::npos);
    assert(diff.find("1 unchanged") != std::string::npos);
    b.output_truncated = true;
    assert(compare_outputs(a, b).find("Truncated") != std::string::npos);
    a.output_available = false;
    assert(compare_outputs(a, b).find("unavailable") != std::string::npos);
    b.output.clear();
    b.output_truncated = false;
    b.command = "echo '```'";
    auto md = selected_document({&a, &b}, false);
    assert(md.find("````sh\n") != std::string::npos);
    assert(md.find("unavailable") != std::string::npos);
    auto json = selected_document({&a, &b}, true);
    auto *root = json_from_string(json.c_str(), nullptr);
    assert(root);
    auto *records = json_object_get_array_member(json_node_get_object(root), "records");
    auto *first = json_array_get_object_element(records, 0);
    auto *second = json_array_get_object_element(records, 1);
    assert(json_object_get_int_member(first, "id") == 42);
    assert(!json_object_get_boolean_member(first, "output_available"));
    assert(!json_object_has_member(first, "output"));
    assert(json_object_get_boolean_member(second, "output_available"));
    assert(std::string(json_object_get_string_member(second, "output")).empty());
    json_node_unref(root);
    try {
        selected_document(Selection(65, &a), false);
        assert(false);
    } catch (const std::invalid_argument &) {
    }
    b.output.resize(8 * 1024 * 1024, 'z');
    try {
        selected_document({&b}, true);
        assert(false);
    } catch (const std::length_error &) {
    }
}
