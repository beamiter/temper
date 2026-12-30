#include "notebook.hpp"
#include "files.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace {
namespace fs = std::filesystem;

GtkWidget *find(GtkWidget *root, GType type, const char *text) {
    if (g_type_is_a(G_OBJECT_TYPE(root), type)) {
        auto *value = GTK_IS_BUTTON(root) ? gtk_button_get_label(GTK_BUTTON(root))
                                          : gtk_label_get_text(GTK_LABEL(root));
        if (g_strcmp0(value, text) == 0)
            return root;
    }
    for (auto *child = gtk_widget_get_first_child(root); child; child = gtk_widget_get_next_sibling(child))
        if (auto *match = find(child, type, text))
            return match;
    return nullptr;
}

GtkWidget *wait_for(GtkWidget *root, GType type, const char *text) {
    auto limit = g_get_monotonic_time() + 5000000;
    while (g_get_monotonic_time() < limit) {
        if (auto *match = find(root, type, text))
            return match;
        g_main_context_iteration(nullptr, false);
        g_usleep(1000);
    }
    throw std::runtime_error(std::string("Missing widget: ") + text);
}

GtkWidget *window(const char *title) {
    auto *windows = gtk_window_get_toplevels();
    for (guint i = 0; i < g_list_model_get_n_items(windows); ++i) {
        g_autoptr(GtkWindow) w = GTK_WINDOW(g_list_model_get_item(windows, i));
        if (g_strcmp0(gtk_window_get_title(w), title) == 0)
            return GTK_WIDGET(w);
    }
    throw std::runtime_error(std::string("Missing window: ") + title);
}

void click(GtkWidget *root, const char *label) {
    auto *b = wait_for(root, GTK_TYPE_BUTTON, label);
    assert(gtk_widget_is_sensitive(b));
    g_signal_emit_by_name(b, "clicked");
}

int count_buffers(GtkWidget *widget, const std::string &text) {
    int count = 0;
    if (GTK_IS_TEXT_VIEW(widget)) {
        auto *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget));
        GtkTextIter first, last;
        gtk_text_buffer_get_bounds(buffer, &first, &last);
        g_autofree char *value = gtk_text_buffer_get_text(buffer, &first, &last, false);
        count = text == value;
    }
    for (auto *w = gtk_widget_get_first_child(widget); w; w = gtk_widget_get_next_sibling(w))
        count += count_buffers(w, text);
    return count;
}

void notebook_dialogs() {
    g_autofree char *tmp = g_dir_make_tmp("temper-notebook-XXXXXX", nullptr);
    assert(tmp);
    auto home = fs::canonical(tmp);
    auto dir = home / "笔记 folder";
    fs::create_directory(dir);
    auto file = dir / "Demo.JtNb.MD";
    std::ofstream(file) << "```shell\npwd -P\n```\n```sh\npwd -P\n```\n";
    auto *parent = GTK_WINDOW(gtk_window_new());
    bool allow = false;
    auto *tree = temper::files_panel(dir.string(), {}, [&](std::string path) {
        assert(path == file.string());
        if (allow)
            temper::notebook(parent, home.string(), path, "/bin/sh");
        return allow;
    });
    gtk_window_set_child(parent, tree);
    gtk_window_present(parent);

    // Follow the same path as a file selected outside the menu's initial folder.
    temper::notebook(parent, home.string(), file.string(), "/bin/sh");
    auto *viewer = window("Temper · Notebook");
    assert(find(viewer, GTK_TYPE_LABEL, "/bin/sh"));
    click(viewer, "Run cell");
    wait_for(viewer, GTK_TYPE_LABEL, "Exit 0");
    assert(count_buffers(viewer, dir.string() + "\n") == 1);
    gtk_window_destroy(GTK_WINDOW(viewer));

    click(tree, "Demo.JtNb.MD");
    auto *preview = window("Local source preview");
    assert(!find(preview, GTK_TYPE_BUTTON, "Run cell"));
    gtk_window_destroy(GTK_WINDOW(preview));
    allow = true;
    click(tree, "Demo.JtNb.MD");
    viewer = window("Temper · Notebook");
    click(viewer, "Run All");
    auto *review = window("Review notebook commands");
    assert(count_buffers(review, dir.string()) == 1);
    assert(count_buffers(viewer, dir.string() + "\n") == 0);
    click(review, "Run reviewed cells");
    wait_for(viewer, GTK_TYPE_LABEL, "All cells completed");
    assert(count_buffers(viewer, dir.string() + "\n") == 2);
    gtk_window_destroy(parent);
    fs::remove_all(home);
}
} // namespace

int main() {
    using temper::is_notebook_path;
    using temper::parse_notebook;
    assert(is_notebook_path("welcome.jtnb.md"));
    assert(is_notebook_path("/tmp/笔记.JtNb.Md"));
    assert(!is_notebook_path("jtnb.md") && !is_notebook_path("readme.md"));
    assert(!is_notebook_path("file.jtnb.md.bak") && !is_notebook_path("file.jtnb.md/notes"));
    auto segments =
        parse_notebook("# Notebook\n```bash\r\nprintf hello\r\n```\r\n```Python\nprint(42)\n```\n```\necho "
                       "yes\n```\n```sh\nfalse");
    assert(segments.size() == 5);
    assert(!segments[0].code);
    assert(segments[1].runnable && segments[1].text == "printf hello\n");
    assert(!segments[2].runnable && segments[2].code);
    assert(segments[3].runnable);
    assert(!segments[4].runnable);
    assert(!parse_notebook("```sh\necho \u202Etest\n```")[0].runnable);
    assert(!parse_notebook("```bash\n\x1b[0m\n```")[0].runnable);
    for (auto &lang : {"SH", "shell", "bash", "fish", "zsh", "powershell", "pwsh"})
        assert(parse_notebook(std::string("```") + lang + "\ntrue\n```")[0].runnable);
    auto rejected = [](std::string input) {
        try {
            parse_notebook(input);
        } catch (const std::runtime_error &) {
            return true;
        }
        return false;
    };
    assert(rejected(std::string(1 << 21, '#')));
    assert(rejected(std::string("a\0b", 3)));
    std::string many;
    for (int i = 0; i < 129; ++i)
        many += "```sh\ntrue\n```\n";
    assert(rejected(many));
    if (gtk_init_check())
        notebook_dialogs();
}
