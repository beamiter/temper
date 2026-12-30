#include "session_import.hpp"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sys/stat.h>

using namespace temper::session;
using namespace std;
namespace fs = std::filesystem;

namespace {
const string anvil = R"({"active":1,"ai_conversation":"never copy a chat","tabs":[
 {"title":"Internal","custom_title":true,"private_title":true,
  "layout":{"type":"leaf","mode":"shell","cwd":"/not-local","cwd_external":true}},
 {"title":"项目 A","custom_title":true,"pinned":true,"focused_leaf":1,
  "layout":{"type":"split","orientation":"h","position":340,
    "start":{"type":"leaf","mode":"vte","cwd":"/","sid":"private id"},
    "end":{"type":"leaf","mode":"chat","cwd":"/","cmds":["ssh","host"]}}}
]})";

const string forge = R"(current_page=0
ai_conversation=ignored
tab=Editor	{"type":"split","orientation":"v","position":120,"start":{"type":"leaf","sid":"a","dir":"/","presentation":"block","pinned":true,"custom_title":true},"end":{"type":"leaf","presentation":"unified","dir":"/remote","sid":"b","remote_name":"never connect"}}
tab=Private	{"type":"leaf","sid":"c","dir":"/","private_title":true,"custom_title":true}
)";

GtkWidget *find_widget(GtkWidget *root, GType type, string_view title = {}) {
    if (g_type_is_a(G_OBJECT_TYPE(root), type) &&
        (title.empty() || (GTK_IS_BUTTON(root) && gtk_button_get_label(GTK_BUTTON(root)) &&
                           gtk_button_get_label(GTK_BUTTON(root)) == title)))
        return root;
    for (auto *child = gtk_widget_get_first_child(root); child; child = gtk_widget_get_next_sibling(child))
        if (auto *found = find_widget(child, type, title))
            return found;
    return nullptr;
}

void preview(const string &file) {
    if (!gtk_init_check()) {
        cout << "Run under Xvfb to test explicit import confirmation\n";
        return;
    }
    ofstream(file) << anvil;
    Preview result;
    choose_layout(nullptr, [&](Preview reviewed) { result = std::move(reviewed); });
    auto *window = GTK_WIDGET(g_list_model_get_item(gtk_window_get_toplevels(), 0));
    auto *path = GTK_EDITABLE(find_widget(window, GTK_TYPE_ENTRY));
    auto *submit = find_widget(window, GTK_TYPE_BUTTON, "Preview");
    auto *open = find_widget(window, GTK_TYPE_BUTTON, "Open local tabs");
    assert(path && submit && open && !gtk_widget_get_sensitive(open));
    gtk_editable_set_text(path, file.c_str());
    auto review = [&] {
        g_signal_emit_by_name(submit, "clicked");
        auto deadline = g_get_monotonic_time() + 5000000;
        while (!gtk_widget_get_sensitive(submit) && g_get_monotonic_time() < deadline) {
            g_main_context_iteration(nullptr, false);
            g_usleep(1000);
        }
        assert(gtk_widget_get_sensitive(open));
        assert(result.pages.empty());
    };
    review();
    gtk_editable_set_text(path, "/other");
    assert(!gtk_widget_get_sensitive(open));
    gtk_editable_set_text(path, file.c_str());
    review();
    ofstream(file) << "tab=/\n"; // swapping files never changes the reviewed object
    g_signal_emit_by_name(open, "clicked");
    assert(result.source == "Anvil" && result.pages.size() == 2);
    g_object_unref(window);
}
} // namespace

int main() {
    auto *root = g_dir_make_tmp("temper-import-XXXXXX", nullptr);
    assert(root);
    string base = root;
    g_free(root);
    auto file = base + "/tabs.state";
    auto save = [&](const string &data) {
        ofstream(file) << data;
        chmod(file.c_str(), 0600);
    };
    auto parse = [&](const string &data) {
        save(data);
        auto stamp = fs::last_write_time(file);
        auto layout = read_layout(file);
        assert(fs::last_write_time(file) == stamp);
        ifstream contents(file);
        assert(string(istreambuf_iterator<char>(contents), {}) == data);
        return layout;
    };
    auto bad = [&](const string &data) {
        save(data);
        try {
            read_layout(file);
        } catch (const runtime_error &) {
            return;
        }
        assert(false);
    };
    auto wrapped =
        R"({"format":"anvil-session","version":1,"payload":{"kind":"workspace","session":)" + anvil + "}}";
    for (auto &fixture : {anvil, wrapped}) {
        auto result = parse(fixture);
        assert(result.source == "Anvil" && result.pages.size() == 2 && result.panes == 3);
        assert(result.pages.front().privacy && result.pages.front().name.empty());
        auto &page = result.pages.back();
        assert(page.name == "项目 A" && page.active && page.pinned && page.nodes.size() == 3);
        assert(page.nodes[0].type == "columns" && page.nodes[0].position == 340);
        assert(page.nodes[1].type == "shell" && page.nodes[1].cwd == "/" && !page.nodes[1].active);
        assert(page.nodes[2].active && page.nodes[2].type == "chat" && page.nodes[2].cwd == g_get_home_dir());
        assert(result.home_substitutions == 2);
    }
    auto other = parse(forge);
    assert(other.source == "Forge" && other.panes == 3 && other.pages.size() == 2);
    auto &page = other.pages.front();
    assert(page.active && page.name == "Editor" && page.pinned);
    assert(page.nodes[0].type == "rows" && page.nodes[0].position == 120);
    assert(page.nodes[1].type == "block" && page.nodes[1].active && page.nodes[2].type == "unified");
    assert(page.nodes[2].cwd == g_get_home_dir());
    assert(other.pages[1].name.empty() && other.pages[1].privacy);
    assert(parse("current_page=3\ntab=/\ntab=Two\t/\ntab=Three\t/\tsid\ntab=Four\t/\tsid\tignored\n")
               .pages[3]
               .active);
    assert(parse("tab=escaped\\\\name\t/\n").pages.front().name == "escaped\\name");
    bad(R"({"format":"anvil-session","version":1,"payload":{"kind":"empty"}})");
    bad(R"({"active":0,"tabs":[]})");
    bad("tab=project\t{bad json}");
    bad("current_page=1\ntab=/");
    bad("tab=");
    bad("tab=invalid\t{\"type\":\"leaf\"}");
    bad("tab=relative");
    bad("tab=/work/../");
    bad("tab=host\tssh://example.net");
    bad("tab=bad\t{\"type\":\"leaf\",\"dir\":\"/\",\"dir\":\"/\",\"sid\":\"s\"}");
    bad("tab=bad\t{\"type\":\"leaf\",\"dir\":\"/\\\\u0000bad\",\"sid\":\"s\"}");
    string deep = R"({"type":"leaf","dir":"/","sid":"ignored"})";
    const string leaf = deep;
    auto split = [](const string &a, const string &b) {
        return R"({"type":"split","orientation":"h","position":80,"start":)" + a + ",\"end\":" + b + "}";
    };
    for (int i = 0; i < 16; ++i)
        deep = split(leaf, deep);
    bad("tab=deep\t" + deep);
    string many;
    for (int i = 0; i < 33; ++i)
        many += "tab=/\n";
    bad(many);
    string tree = leaf;
    for (int i = 0; i < 4; ++i)
        tree = split(tree, tree);
    string full;
    for (int i = 0; i < 4; ++i)
        full += "tab=all\t" + tree + "\n";
    assert(parse(full).panes == 64);
    bad(full + "tab=/\n");
    fs::create_symlink(file, base + "/symlink.state");
    try {
        read_layout(base + "/symlink.state");
        assert(false);
    } catch (const runtime_error &) {
    }
    preview(file);
    fs::remove_all(base);
}
