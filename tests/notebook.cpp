#include "notebook.hpp"
#include "files.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace {
namespace fs = std::filesystem;

std::string contents(GtkTextBuffer *buffer) {
    GtkTextIter first, last;
    gtk_text_buffer_get_bounds(buffer, &first, &last);
    g_autofree char *text = gtk_text_buffer_get_text(buffer, &first, &last, false);
    return text;
}

GtkWidget *find(GtkWidget *root, GType type, const char *text) {
    if (g_type_is_a(G_OBJECT_TYPE(root), type)) {
        if (GTK_IS_TEXT_VIEW(root)) {
            if (contents(gtk_text_view_get_buffer(GTK_TEXT_VIEW(root))) == text)
                return root;
        } else {
            auto *value = GTK_IS_BUTTON(root) ? gtk_button_get_label(GTK_BUTTON(root))
                                              : gtk_label_get_text(GTK_LABEL(root));
            if (g_strcmp0(value, text) == 0)
                return root;
        }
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
    auto end = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
    do {
        for (guint i = 0; i < g_list_model_get_n_items(windows); ++i) {
            g_autoptr(GtkWindow) w = GTK_WINDOW(g_list_model_get_item(windows, i));
            if (g_strcmp0(gtk_window_get_title(w), title) == 0)
                return GTK_WIDGET(w);
        }
        g_main_context_iteration(nullptr, false);
        g_usleep(1000);
    } while (g_get_monotonic_time() < end);
    throw std::runtime_error(std::string("Missing window: ") + title);
}

void click(GtkWidget *root, const char *label) {
    auto *b = wait_for(root, GTK_TYPE_BUTTON, label);
    assert(gtk_widget_is_sensitive(b));
    g_signal_emit_by_name(b, "clicked");
}

int count_buffers(GtkWidget *widget, const std::string &text) {
    int count = 0;
    if (GTK_IS_TEXT_VIEW(widget))
        count = contents(gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget))) == text;
    for (auto *w = gtk_widget_get_first_child(widget); w; w = gtk_widget_get_next_sibling(w))
        count += count_buffers(w, text);
    return count;
}

void notebook_streams() {
    g_autofree char *tmp = g_dir_make_tmp("temper-streams-XXXXXX", nullptr);
    assert(tmp);
    auto home = fs::canonical(tmp);
    auto file = home / "streams.jtnb.md";
    // Each gate opens only after the first bytes have reached the actual text buffers.
    std::ofstream(file) << R"(~~~bash
wait_for_gate() {
    while [ ! -f "$1" ]; do
        (( SECONDS < 12 )) || exit 1
        sleep 0.02
    done
}
if [ -f cap ]; then
    printf 'e\346' >&2
    wait_for_gate fill
    printf '%0127d\n' {1..2047}
    printf '%0124d\344\270\255' 0
elif [ -f again ]; then
    printf '\270\255!\000\377x\360\237'
    printf '\226\207' >&2
else
    printf 'abc\344'
    printf 'uvw\346\226' >&2
    wait_for_gate go
    printf '\270\255xyz\360\237'
    printf '\207\303' >&2
    wait_for_gate end
    printf '\231\202'
    printf '\251' >&2
fi
~~~
)";
    auto *parent = GTK_WINDOW(gtk_window_new());
    gtk_window_present(parent);
    temper::notebook(parent, home.string(), file.string());
    auto *viewer = window("Temper · Notebook");
    auto output = [&](const char *prefix) {
        return gtk_text_view_get_buffer(GTK_TEXT_VIEW(wait_for(viewer, GTK_TYPE_TEXT_VIEW, prefix)));
    };
    auto signal = [&](const char *name) { std::ofstream(home / name) << "ready"; };
    click(viewer, "Run cell");
    auto *out = output("abc");
    auto *err = output("uvw");
    GtkTextIter first, last;
    gtk_text_buffer_get_iter_at_offset(out, &first, 1);
    gtk_text_buffer_place_cursor(out, &first);
    gtk_text_buffer_get_bounds(err, &first, &last);
    gtk_text_buffer_select_range(err, &first, &last);
    signal("go");
    assert(output("abc中xyz") == out && output("uvw文") == err);
    signal("end");
    wait_for(viewer, GTK_TYPE_LABEL, "Exit 0");
    assert(contents(out) == "abc中xyz🙂" && contents(err) == "uvw文é");
    gtk_text_buffer_get_iter_at_mark(out, &first, gtk_text_buffer_get_insert(out));
    assert(gtk_text_iter_get_offset(&first) == 1);
    assert(gtk_text_buffer_get_selection_bounds(err, &first, &last));
    assert(gtk_text_iter_get_offset(&first) == 0 && gtk_text_iter_get_offset(&last) == 3);

    fs::remove(home / "go");
    click(viewer, "Run cell");
    assert(output("abc") == out && output("uvw") == err);
    click(viewer, "Stop");
    wait_for(viewer, GTK_TYPE_LABEL, "Stopped");
    assert(contents(out) == "abc�" && contents(err) == "uvw�");
    signal("again");
    click(viewer, "Run cell");
    wait_for(viewer, GTK_TYPE_LABEL, "Exit 0");
    assert(contents(out) == "��!��x�" && contents(err) == "��");

    // stderr consumes two raw bytes, leaving room for only two bytes of the last character.
    signal("cap");
    click(viewer, "Run cell");
    assert(output("e") == err);
    signal("fill");
    wait_for(viewer, GTK_TYPE_LABEL, "Exit 0 · output truncated");
    auto capped = contents(out);
    assert(capped.size() == 2047 * 128 + 124 + 3 && capped.ends_with("�"));
    assert(contents(err) == "e�");
    gtk_window_destroy(parent);
    fs::remove_all(home);
}

void notebook_dialogs() {
    g_autofree char *tmp = g_dir_make_tmp("temper-notebook-XXXXXX", nullptr);
    assert(tmp);
    auto home = fs::canonical(tmp);
    auto dir = home / "笔记 folder";
    fs::create_directory(dir);
    auto file = dir / "Demo.JtNb.MD";
    std::ofstream(file) << "  ~~~shell\npwd -P\n  ~~~~\n```sh\npwd -P\n```\n"
                        << "~~~~text\n```sh\necho example\n```\n~~~~\n~~~sh\necho unfinished\n";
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
    assert(count_buffers(review, "pwd -P\n") == 2);
    assert(!find(review, GTK_TYPE_LABEL, "Cell 3 · sh"));
    assert(!count_buffers(review, "echo example\n") && !count_buffers(review, "echo unfinished\n"));
    assert(count_buffers(viewer, dir.string() + "\n") == 0);
    click(review, "Run reviewed cells");
    wait_for(viewer, GTK_TYPE_LABEL, "All cells completed");
    assert(count_buffers(viewer, dir.string() + "\n") == 2);
    gtk_window_destroy(parent);
    fs::remove_all(home);
}

void notebook_fences() {
    using temper::parse_notebook;
    auto cells = parse_notebook("  ~~~SH title=`demo`\r\necho tilde\r\n   ~~~~ \t\r\n"
                                "````bash\necho ``` literal\n```\n````\n");
    assert(cells.size() == 2);
    assert(cells[0].runnable && cells[0].language == "sh" && cells[0].text == "echo tilde\n");
    assert(cells[1].runnable && cells[1].text == "echo ``` literal\n```\n");
    // A shorter fence, wrong marker, indented marker or trailing text stays in the body.
    std::string body = "~~~\n````\n    ~~~~\n~~~~ comment\n";
    auto nested = parse_notebook("   ~~~~text\n" + body + "~~~~\n~~~\ntrue\n~~~");
    assert(nested.size() == 2 && nested[0].code && !nested[0].runnable && nested[0].text == body);
    assert(nested[1].runnable && nested[1].language.empty());
    auto plain = parse_notebook("    ~~~sh\n\t```bash\n~~sh\n```sh title=`oops`\n");
    assert(plain.size() == 1 && !plain[0].code);
    for (std::string open : {"~~~sh", "````bash"}) {
        std::string input = "intro\n" + open + "\n```sh\necho example\n```\n";
        auto unfinished = parse_notebook(input);
        assert(unfinished.size() == 1 && !unfinished[0].code && !unfinished[0].runnable);
        assert(unfinished[0].text == input);
    }
    auto space = parse_notebook("~~~\u2003sh\u00a0demo\ntrue\n~~~\u2003");
    assert(space.size() == 1 && space[0].runnable && space[0].language == "sh");
    for (auto hidden : {"\u00a0", "\u034f", "\u202e", "\ufe0f", "\U000e0020", "\x1b"})
        assert(!parse_notebook(std::string("~~~sh\necho ") + hidden + "test\n~~~")[0].runnable);
}
} // namespace

int main() {
    using temper::is_notebook_path;
    using temper::parse_notebook;
    notebook_fences();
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
    assert(!segments[4].code && !segments[4].runnable && segments[4].text == "```sh\nfalse\n");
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
    assert(rejected("~~~sh\n" + std::string(256 << 10, 'x') + "\n~~~"));
    assert(rejected(std::string("a\0b", 3)));
    std::string many;
    for (int i = 0; i < 129; ++i)
        many += i % 2 ? "```sh\ntrue\n```\n" : "~~~sh\ntrue\n~~~\n";
    assert(rejected(many));
    if (gtk_init_check()) {
        notebook_streams();
        notebook_dialogs();
    }
}
