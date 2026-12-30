#include "media.hpp"
#include "media_clip.hpp"
#include "terminal.hpp"
#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>

using namespace temper;
using namespace std;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
static bool wait_for(const function<bool()> &ready) {
    auto limit = chrono::steady_clock::now() + 6s;
    while (!ready() && chrono::steady_clock::now() < limit) {
        while (g_main_context_iteration(nullptr, false)) {
        }
        this_thread::sleep_for(8ms);
    }
    return ready();
}
// Look at the rendered widget rather than just the parser state. This catches
// stale overlays and differences between scrollback coordinates and pixels.
static bool magenta(GtkWidget *overlay) {
    int w = gtk_widget_get_width(overlay), h = gtk_widget_get_height(overlay);
    if (w <= 0 || h <= 0)
        return false;
    g_autoptr(GdkPaintable) surface = gtk_widget_paintable_new(overlay);
    GtkSnapshot *snapshot = gtk_snapshot_new();
    gdk_paintable_snapshot(surface, snapshot, w, h);
    g_autoptr(GskRenderNode) node = gtk_snapshot_free_to_node(snapshot);
    if (!node)
        return false;
    auto *pixels = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    auto *cr = cairo_create(pixels);
    gsk_render_node_draw(node, cr);
    cairo_destroy(cr);
    cairo_surface_flush(pixels);
    int count = 0;
    for (int y = 0; y < h; ++y) {
        auto *line = reinterpret_cast<uint32_t *>(cairo_image_surface_get_data(pixels) +
                                                  y * cairo_image_surface_get_stride(pixels));
        for (int x = 0; x < w; ++x)
            if (((line[x] >> 16) & 255) > 230 && ((line[x] >> 8) & 255) < 30 && (line[x] & 255) > 230)
                ++count;
    }
    cairo_surface_destroy(pixels);
    return count > 1200;
}
static void clip_test(const fs::path &dir) {
    if (!fs::exists("/usr/bin/ffmpeg"))
        return;
    auto video = dir / "sample.mp4";
    g_autoptr(GSubprocess) encoder = g_subprocess_new(
        G_SUBPROCESS_FLAGS_NONE, nullptr, "/usr/bin/ffmpeg", "-nostdin", "-v", "error", "-f", "lavfi", "-i",
        "testsrc=size=96x64:rate=10", "-t", "0.7", "-c:v", "mpeg4", "-threads", "1", video.c_str(), nullptr);
    assert(encoder && g_subprocess_wait_check(encoder, nullptr, nullptr));
    ifstream data(video, ios::binary);
    MediaEvent e;
    e.format = "mp4";
    e.bytes.assign(istreambuf_iterator<char>(data), {});
    auto clip = MediaClip::open(e);
    assert(clip && wait_for([&] { return clip->frame() != nullptr; }));
    auto *first = clip->frame();
    g_object_ref(first);
    assert(wait_for([&] { return clip->frame() != first; }));
    g_object_unref(first);
    assert(wait_for([&] { return !clip->playing(); }));
}
int main() {
    g_autofree char *temp = g_dir_make_tmp("temper-media-XXXXXX", nullptr);
    assert(temp);
    fs::path dir(temp);
    clip_test(dir);
    if (!gtk_init_check()) {
        fs::remove_all(dir);
        return 0;
    }
    g_setenv("HOME", temp, true);
    ofstream(dir / ".bashrc") << "PS1='ready> '\n";
    auto t = make_shared<Terminal>();
    auto *w = GTK_WINDOW(gtk_window_new());
    auto *overlay = GTK_OVERLAY(gtk_overlay_new());
    gtk_window_set_child(w, GTK_WIDGET(overlay));
    gtk_overlay_set_child(overlay, t->widget());
    assert(attach_media(t->vte, overlay));
    gtk_window_present(w);
    vector<Block> blocks;
    t->completed = [&](Block b, long) { blocks.push_back(std::move(b)); };
    t->spawn(temp, {"/bin/bash"}, true);
    if (!wait_for([&] { return t->alive() && t->text().find("ready>") != string::npos; })) {
        cerr << "Bash did not start: " << t->text() << "\n";
        return 1;
    }
    auto send = [&](const string &s) {
        auto prior = blocks.size();
        t->note_input();
        vte_terminal_feed_child(t->vte, (s + "\r").c_str(), -1);
        assert(wait_for([&] { return blocks.size() == prior + 1; }));
    };
    t->paste("printf '你好\\n'");
    send("");
    assert(blocks.back().output == "你好");
    send("stty size");
    auto expected = to_string(vte_terminal_get_row_count(t->vte)) + " " +
                    to_string(vte_terminal_get_column_count(t->vte));
    assert(blocks.back().output == expected);
    g_autoptr(GdkPixbuf) image = gdk_pixbuf_new(GDK_COLORSPACE_RGB, false, 8, 50, 42);
    gdk_pixbuf_fill(image, 0xf80affff);
    g_autofree gchar *encoded = nullptr;
    gsize length = 0;
    assert(gdk_pixbuf_save_to_buffer(image, &encoded, &length, "png", nullptr, nullptr));
    g_autofree gchar *base64 = g_base64_encode((guchar *)encoded, length);
    ofstream(dir / "fixture") << "before\n\033]1337;File=inline=1:" << base64 << "\aafter\n";
    send("cat fixture");
    assert(media_images(t->vte) == 1);
    assert(wait_for([&] { return magenta(GTK_WIDGET(overlay)); }));
    assert(blocks.back().output.find("before\n[png #1]") != string::npos);
    assert(blocks.back().output.ends_with("after"));
    send("printf '\\033_Ga=d,d=a;\\033\\\\'");
    assert(media_images(t->vte) == 0);
    assert(wait_for([&] { return !magenta(GTK_WIDGET(overlay)); }));
    if (!vte_terminal_get_enable_sixel(t->vte)) {
        ofstream(dir / "sixel") << "\033Pq#1;2;100;0;100!40~\033\\";
        send("cat sixel");
        assert(media_images(t->vte) == 1);
    }
    send("false");
    assert(blocks.back().status == 1);
    vte_terminal_feed_child(t->vte, "exit\r", -1);
    assert(wait_for([&] { return !t->alive(); }));
    gtk_window_destroy(w);
    t.reset();
    fs::remove_all(dir);
}
