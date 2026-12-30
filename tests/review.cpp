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
    GtkWidget *compare{}, *select_all{}, *clear{}, *json{}, *query{}, *baseline{};
    GtkEventController *keys{};

    explicit Inspector(GtkWindow *w) {
        assert(w);
        scan(GTK_WIDGET(w));
        g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(GTK_WIDGET(w));
        for (guint i = 0; i < g_list_model_get_n_items(controllers); ++i) {
            g_autoptr(GtkEventController) c = GTK_EVENT_CONTROLLER(g_list_model_get_item(controllers, i));
            if (!g_strcmp0(gtk_event_controller_get_name(c), "temper-review-shortcuts"))
                keys = c;
        }
        assert(buffer && compare && select_all && clear && json && query && baseline && keys);
    }
    void scan(GtkWidget *w) {
        if (GTK_IS_CHECK_BUTTON(w))
            checks.push_back(w);
        if (GTK_IS_SEARCH_ENTRY(w))
            query = w;
        if (GTK_IS_TEXT_VIEW(w))
            buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(w));
        if (GTK_IS_BUTTON(w)) {
            const auto *text = gtk_button_get_label(GTK_BUTTON(w));
            string_view name = text ? text : "";
            if (name == "Compare 2 outputs" || name == "Compare previous run" ||
                name == "Compare with baseline")
                compare = w;
            else if (name == "Set baseline" || name == "Clear baseline")
                baseline = w;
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
    void filter(const char *s) {
        gtk_editable_set_text(GTK_EDITABLE(query), s);
        g_signal_emit_by_name(query, "search-changed");
    }
    bool press(guint key, GdkModifierType mods = GDK_ALT_MASK, bool release = true) {
        gboolean handled = false;
        g_signal_emit_by_name(keys, "key-pressed", key, 0, mods, &handled);
        if (release)
            g_signal_emit_by_name(keys, "key-released", key, 0, mods);
        return handled;
    }
};

void test_pairs() {
    vector<Block> records{
        {"build", "oldest", "/src", 0, 0, 0, 40},     {"build", "closest", "/src", 0, 0, 0, 90},
        {"build ", "space", "/src", 0, 0, 0, 33},     {"Build", "case", "/src", 0, 0, 0, 34},
        {"build", "elsewhere", "/src/", 0, 0, 0, 26}, {"build", "chosen", "/src", 0, 0, 0, 3},
        {"build", "later", "/src", 0, 0, 0, 1}};
    auto pair = resolve_comparison(&records, {3});
    assert(pair.size() == 2 && pair[0]->id == 90 && pair[1]->id == 3);
    assert(resolve_comparison(&records, {40}).empty());
    assert(resolve_comparison(nullptr, {3}).empty());
    assert(resolve_comparison(&records, {999}).empty());
    assert(resolve_comparison(&records, {3}, 3).empty());
    assert(resolve_comparison(&records, {3}, 999).empty());
    assert(resolve_comparison(&records, {3, 1, 90}).empty());
    assert(resolve_comparison(&records, {3}, 1) == resolve_selection(&records, {3, 1}));
    assert(resolve_comparison(&records, {26, 90}, 1) == resolve_selection(&records, {90, 26}));
    records[1].output_available = false;
    assert(resolve_comparison(&records, {3}) == pair); // never skip an unavailable snapshot
    records[1].output_available = true;
    records[1].output_truncated = true;
    assert(resolve_comparison(&records, {3}) == pair);
    auto duplicate = records.front();
    duplicate.id = 90;
    records.push_back(duplicate);
    assert(resolve_comparison(&records, {3}).empty());
    records.back().id = 3;
    assert(resolve_comparison(&records, {3}).empty());
    auto incomplete = [](string cmd, string path) {
        vector<Block> records{{cmd, "A", path, 0, 0, 0, 14}, {cmd, "B", path, 0, 0, 0, 5}};
        assert(resolve_comparison(&records, {5}).empty());
        assert(resolve_comparison(&records, {5, 14}).size() == 2);
        assert(resolve_comparison(&records, {5}, 14).size() == 2);
    };
    for (auto command : {"", " \t　", "[command too long to report]", "(command capture unavailable)",
                         "build\uFFFD", "\xff"})
        incomplete(command, "/src");
    incomplete(string("build\0extra", 11), "/src");
    for (auto path : {"", "/bad\uFFFD", "/bad\xff"})
        incomplete("build", path);
}

void test_comparison_controls(GtkWindow *parent) {
    vector<Block> records{{"make", "first\n", "/a", 0, 0, 0, 50},
                          {"make", "previous\n", "/a", 0, 0, 0, 60},
                          {"other", "different\n", "/b", 0, 0, 0, 41},
                          {"make", "current\n", "/a", 0, 0, 0, 2}};
    ReviewIds selected;
    ReviewContext source{[&] { return &records; }, [&](ReviewIds ids) { selected = std::move(ids); },
                         [](string) { assert(false); }, [](string) { assert(false); }};
    auto *w = review(parent, source, {2}, review_compare);
    Inspector r(w);
    assert(r.preview().find("- previous\n+ current") != string::npos);
    assert(r.press(GDK_KEY_Escape, GdkModifierType(0)) && r.preview().find("Before") == string::npos);
    r.filter("current");
    assert(!gtk_widget_get_visible(r.checks[2]));
    assert(r.press(GDK_KEY_r) && r.preview().find("- previous\n+ current") != string::npos);
    assert(r.press(GDK_KEY_b, GDK_ALT_MASK, false));
    assert(r.press(GDK_KEY_b)); // key repeat does not clear the baseline
    assert(selected.empty() && !gtk_widget_get_sensitive(r.compare));
    r.filter("no matches");
    assert(gtk_widget_get_sensitive(r.baseline));
    r.filter("different");
    r.pick(1, true);
    assert(selected == ReviewIds{41} && gtk_widget_get_sensitive(r.compare));
    assert(r.press(GDK_KEY_r) && r.preview().find("- different\n+ current") != string::npos);
    assert(r.press(GDK_KEY_Escape, GdkModifierType(0)) && gtk_widget_get_sensitive(r.compare));
    assert(r.press(GDK_KEY_b) && !gtk_widget_get_sensitive(r.compare));
    g_signal_emit_by_name(r.baseline, "clicked");
    r.filter("");
    r.pick(0, true);
    r.pick(2, true);
    assert(r.press(GDK_KEY_r) && r.preview().find("- previous\n+ current") != string::npos);
    r.pick(2, false);
    records.erase(records.begin() + 2); // baseline disappears, no automatic fallback
    assert(r.press(GDK_KEY_r) && !gtk_widget_get_sensitive(r.compare));
    assert(r.preview().find("Before") == string::npos);
    gtk_window_destroy(w);

    w = review(parent, source, {2}, review_compare);
    Inspector stale(w);
    assert(gtk_widget_get_sensitive(stale.compare));
    records.erase(records.begin() + 1);
    assert(stale.press(GDK_KEY_Escape, GdkModifierType(0)));
    g_signal_emit_by_name(stale.compare, "clicked");
    assert(!gtk_widget_get_sensitive(stale.compare) && stale.preview().find("Before") == string::npos);
    gtk_window_destroy(w);

    source.compare_key_bound = source.baseline_key_bound = true;
    w = review(parent, source, {2});
    Inspector bound(w);
    assert(!bound.press(GDK_KEY_b) && !bound.press(GDK_KEY_r));
    assert(!bound.press(GDK_KEY_b, GdkModifierType(GDK_ALT_MASK | GDK_CONTROL_MASK)));
    g_signal_emit_by_name(bound.compare, "clicked");
    assert(bound.preview().find("- first\n+ current") != string::npos);
    bound.filter("current");
    g_signal_emit_by_name(bound.query, "stop-search");
    assert(!*gtk_editable_get_text(GTK_EDITABLE(bound.query)));
    g_object_ref(w);
    g_signal_emit_by_name(bound.query, "stop-search");
    assert(!gtk_widget_get_visible(GTK_WIDGET(w)));
    g_object_unref(w);
}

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
    test_comparison_controls(parent);
    auto *older = review(parent, source, {5}, review_compare);
    Inspector offscreen(older);
    assert(offscreen.checks.size() == 256 && offscreen.preview().find("- line 4\n+ line 5") != string::npos);
    gtk_window_destroy(older);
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
    test_pairs();
    test_review();
    Block a{"ls", "same\nold\n", "/work", 0, 123, 100, 42};
    Block b{"ls", "same\nnew\n", "/work", 2, 150, 22, 44};
    Block cards[] = {a, b};
    assert(card_transcript(cards) == "ls\nsame\nold\nls\nsame\nnew\n");
    assert(card_transcript(cards, true) == "same\nold\nsame\nnew\n");
    cards[0].output = "old";
    cards[1].output = "new\n\n";
    assert(card_transcript(cards) == "ls\nold\nls\nnew\n\n");
    auto fenced = selected_document({&a, &cards[0], &cards[1]}, false);
    assert(fenced.find("```\nsame\nold\n```") != std::string::npos);
    assert(fenced.find("```\nold\n```") != std::string::npos);
    assert(fenced.find("```\nnew\n\n```") != std::string::npos);
    cards[0].output.clear();
    assert(card_transcript(cards) == "ls\nls\nnew\n\n");
    cards[1].output_available = false;
    assert(!card_transcript(cards));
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
