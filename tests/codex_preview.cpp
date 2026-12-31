#include "excerpt.hpp"
#include "file_access.hpp"
#include "files.hpp"
#include <cassert>
#include <fstream>

namespace {
using namespace std;
using namespace temper;
using local::ProjectRoot;
namespace fs = std::filesystem;

GtkWidget *find(GtkWidget *widget, GType type, const string &text = {}) {
    if (g_type_is_a(G_OBJECT_TYPE(widget), type)) {
        if (text.empty())
            return widget;
        if (GTK_IS_LABEL(widget) && string_view(gtk_label_get_text(GTK_LABEL(widget))).starts_with(text))
            return widget;
        if (GTK_IS_BUTTON(widget) && !g_strcmp0(gtk_button_get_label(GTK_BUTTON(widget)), text.c_str()))
            return widget;
    }
    for (auto *child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child))
        if (auto *match = find(child, type, text))
            return match;
    return nullptr;
}

GtkWidget *preview(GtkWindow *parent) {
    auto *windows = gtk_window_get_toplevels();
    for (guint i = 0; i < g_list_model_get_n_items(windows); ++i) {
        g_autoptr(GtkWindow) w = GTK_WINDOW(g_list_model_get_item(windows, i));
        if (gtk_window_get_transient_for(w) == parent &&
            !g_strcmp0(gtk_window_get_title(w), "Local source preview"))
            return GTK_WIDGET(w);
    }
    return nullptr;
}

struct Dialog {
    GtkWidget *window, *read;
    GtkTextBuffer *buffer;
    GtkPicture *picture;
    Dialog(GtkWindow *parent, const shared_ptr<const ProjectRoot> &root, const string &file, int line = 0,
           int column = 0, int last = 0) {
        preview_reference(parent, file, line, column, last, root);
        window = preview(parent);
        assert(window && !find(window, GTK_TYPE_MENU_BUTTON));
        read = find(window, GTK_TYPE_BUTTON, "Read local file");
        buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(find(window, GTK_TYPE_TEXT_VIEW)));
        picture = GTK_PICTURE(find(window, GTK_TYPE_PICTURE));
        assert(read && gtk_text_buffer_get_char_count(buffer) == 0 && !gtk_picture_get_paintable(picture));
    }
    ~Dialog() { gtk_window_destroy(GTK_WINDOW(window)); }
    void load(const string &expected, const char *action = "Reload") {
        g_signal_emit_by_name(read, "clicked");
        assert(!gtk_widget_get_sensitive(read));
        auto end = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
        while (!gtk_widget_get_sensitive(read) && g_get_monotonic_time() < end) {
            g_main_context_iteration(nullptr, false);
            g_usleep(1000);
        }
        assert(gtk_widget_get_sensitive(read) && read == find(window, GTK_TYPE_BUTTON, action));
        assert(find(window, GTK_TYPE_LABEL, expected));
    }
    string selection() {
        GtkTextIter a, b;
        assert(gtk_text_buffer_get_selection_bounds(buffer, &a, &b));
        g_autofree char *text = gtk_text_buffer_get_text(buffer, &a, &b, true);
        return text;
    }
};

void exercise(const fs::path &dir) {
    auto project = dir / "project", other = dir / "project-copy", old = dir / "moved";
    auto text = project / "src/中文.txt", image = project / "small.png";
    fs::create_directories(project / "src");
    fs::create_directories(other / "src");
    ofstream(text) << "first";
    ofstream(other / "src/中文.txt") << "other project";
    fs::create_directory_symlink(other, project / "link");
    fs::create_symlink(text, project / "alias.txt");
    fs::create_directory_symlink(project, dir / "alias");
    auto root = ProjectRoot::open(project.string() + "/");
    assert(root && root->current() && root->contains(text));
    assert(!ProjectRoot::open("relative") && !ProjectRoot::open("/") && !ProjectRoot::open(text));
    assert(!ProjectRoot::open(dir / "alias") && !ProjectRoot::open(dir / "alias/src"));
    assert(!root->contains(project / "src/../file") && !root->contains(project / ".git/config"));
    assert(!root->contains(other / "src/中文.txt"));
    assert(excerpt::read(text, root.get()) == "first");
    for (auto file : {other / "src/中文.txt", project / "link/src/中文.txt", project / "alias.txt"}) {
        try {
            excerpt::read(file, root.get());
            assert(false);
        } catch (const runtime_error &) {
        }
    }
    if (!gtk_init_check())
        return;
    g_object_set(gtk_settings_get_default(), "gtk-enable-animations", false, nullptr);
    auto *parent = GTK_WINDOW(gtk_window_new());
    gtk_window_present(parent);
    preview_reference(parent, text, 0, 0, 0, {});
    preview_reference(parent, other / "src/中文.txt", 0, 0, 0, root);
    assert(!preview(parent));
    {
        Dialog bare(parent, root, text);
        assert(!find(bare.window, GTK_TYPE_LABEL, "Reported position"));
        fs::rename(project, old);
        fs::rename(other, project);
        assert(!root->current());
        bare.load("The project folder changed", "Retry");
        assert(!gtk_text_buffer_get_char_count(bare.buffer));
        fs::rename(project, other);
        fs::rename(old, project);
        bare.load("Line 1");
        assert(bare.selection() == "first");
    }
    {
        Dialog ref(parent, root, text, 2, 2);
        assert(find(ref.window, GTK_TYPE_LABEL, "Reported position 2:2."));
        ref.load("Invalid position");
        ofstream(text) << "first\r\n中文字符\nthird";
        ref.load("Line 2:2");
        assert(ref.selection() == "文");
        ofstream(text) << "first\n跳转位置\nthird";
        ref.load("Line 2:2");
        assert(ref.selection() == "转");
        ofstream(text) << "first\n中文字符\nthird";
        ref.load("Line 2:2");
        assert(ref.selection() == "文");
        fs::rename(project, old);
        fs::create_directory_symlink(old, project);
        assert(!root->current());
        ref.load("The project folder changed");
        assert(ref.selection() == "文");
        fs::remove(project);
        fs::rename(old, project);
    }
    {
        Dialog range(parent, root, text, 2, 0, 3);
        range.load("Line 2-3");
        assert(range.selection() == "中文字符\nthird");
    }
    {
        g_autoptr(GdkPixbuf) pix = gdk_pixbuf_new(GDK_COLORSPACE_RGB, false, 8, 4, 3);
        gdk_pixbuf_fill(pix, 0xff0000ff);
        assert(gdk_pixbuf_save(pix, image.c_str(), "png", nullptr, nullptr));
        fs::create_symlink(image, project / "alias.png");
        Dialog alias(parent, root, project / "alias.png");
        alias.load("Choose a local regular file", "Retry");
        assert(!gtk_picture_get_paintable(alias.picture));
    }
    {
        Dialog pic(parent, root, image);
        pic.load("4 × 3");
        auto *original = gtk_picture_get_paintable(pic.picture);
        assert(original);
        fs::copy_file(image, other / "small.png");
        fs::rename(project, old);
        fs::rename(other, project);
        pic.load("The project folder changed");
        assert(gtk_picture_get_paintable(pic.picture) == original);
    }
    gtk_window_destroy(parent);
}
} // namespace

int main() {
    g_autofree char *dir = g_dir_make_tmp("temper-codex-preview-XXXXXX", nullptr);
    assert(dir);
    exercise(fs::canonical(dir));
    fs::remove_all(dir);
}
