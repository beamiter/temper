#include "media.hpp"
#include "inline_canvas.hpp"
#include "media_clip.hpp"
#include "terminal.hpp"
#include <cassert>
#include <chrono>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sys/ioctl.h>
#include <termios.h>
#include <thread>
#include <unistd.h>

using namespace temper;
using namespace std;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
static bool wait_for(const function<bool()> &ready) {
    auto limit = chrono::steady_clock::now() + 10s;
    while (!ready() && chrono::steady_clock::now() < limit) {
        while (g_main_context_iteration(nullptr, false)) {
        }
        this_thread::sleep_for(8ms);
    }
    return ready();
}
// Look at the rendered widget rather than just the parser state. This catches
// stale overlays and differences between scrollback coordinates and pixels.
static bool magenta(GtkWidget *overlay, int left = 0, int right = G_MAXINT) {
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
        for (int x = left; x < min(w, right); ++x)
            if (((line[x] >> 16) & 255) > 230 && ((line[x] >> 8) & 255) < 30 && (line[x] & 255) > 230)
                ++count;
    }
    cairo_surface_destroy(pixels);
    return count > 1200;
}
static void placements() {
    auto *window = GTK_WINDOW(gtk_window_new());
    auto *overlay = GTK_OVERLAY(gtk_overlay_new());
    auto terminal = make_shared<Terminal>();
    auto *vte = terminal->vte;
    gtk_window_set_child(window, GTK_WIDGET(overlay));
    gtk_overlay_set_child(overlay, terminal->widget());
    gtk_window_set_default_size(window, 760, 380);
    InlineCanvas canvas(vte, overlay);
    gtk_window_present(window);
    assert(wait_for([&] {
        return gtk_widget_get_mapped(GTK_WIDGET(overlay)) && vte_terminal_get_column_count(vte) >= 50 &&
               vte_terminal_get_row_count(vte) >= 10;
    }));
    auto feed = [&](const string &text) { vte_terminal_feed(vte, text.c_str(), text.size()); };
    vector<KittyStatus> answers;
    auto respond = [&](const MediaEvent &event, KittyStatus status) {
        assert(event.id == 91);
        // Admission and eviction happen only after the reply.
        assert(canvas.count() == (status == KittyStatus::Ok ? 0u : 1u));
        answers.push_back(status);
    };
    MediaParser parser([&](MediaEvent event) { feed(canvas.render(std::move(event), respond)); });
    auto command = [&](const string &keys, const string &payload = "") {
        assert(parser.feed("\033_G" + keys + ";" + payload + "\033\\").empty());
    };
    auto cursor = [&](long x, long y) {
        long col, row;
        vte_terminal_get_cursor_position(vte, &col, &row);
        return col == x && row == y;
    };
    auto *view = GTK_WIDGET(overlay);
    int split = vte_terminal_get_char_width(vte) * 25;
    auto left = [&] { return magenta(view, 0, split); };
    auto right = [&] { return magenta(view, split); };
    auto place = [&](const string &extra) { command("a=p,i=91,c=7,r=3,w=1,h=1," + extra); };
    // A two-pixel strip, magenta then green. Place a different crop in
    // each region of the terminal without touching the foreground text.
    command("a=t,i=91,f=24,s=2,v=1", "/wD/AP8A");
    assert(canvas.count() == 1 && !magenta(view));
    feed("\033[3;5H");
    place("p=1");
    assert(wait_for([&] { return cursor(11, 4) && left() && !right(); }));
    feed("\033[3;35H");
    place("p=2,C=1");
    assert(wait_for([&] { return cursor(34, 2) && left() && right(); }));
    // A failed replacement leaves the old placement undisturbed.
    feed("\033[7;5H");
    place("p=1,x=8");
    assert(wait_for([&] { return cursor(4, 6) && left() && right(); }));
    place("p=1,x=1");
    assert(wait_for([&] { return !left() && right(); }));
    command("a=d,d=i,i=91,p=2");
    assert(canvas.count() == 1 && wait_for([&] { return !magenta(view); }));
    feed("\033[3;5H");
    place("p=3");
    assert(wait_for(left));
    command("a=d,d=I,i=91,p=1");
    assert(canvas.count() == 1 && wait_for(left));
    command("a=d,d=I,i=91,p=3");
    assert(canvas.count() == 0 && wait_for([&] { return !magenta(view); }));
    assert(answers.empty());
    // A pending CUP is not reflected in VTE's cursor until its next update.
    feed("\033[1;999H");
    assert(wait_for([&] { return cursor(vte_terminal_get_column_count(vte) - 1, 0); }));
    feed("\033[3;5H");
    command("a=T,i=91,f=24,s=2,v=1,c=7,r=3,w=1", "/wD/AP8A");
    assert(answers == vector{KittyStatus::Ok});
    assert(canvas.count() == 1 && wait_for(left));
    // Refuse explicit requests that would be silently shrunk, including
    // single-axis aspect fits. Never replace the old image on failure.
    auto rejected = [&](const string &geometry) {
        answers.clear();
        command("a=T,i=91,f=24,s=2,v=1," + geometry, "/wD/AP8A");
        assert(answers == vector{KittyStatus::Unsupported});
        assert(canvas.count() == 1 && wait_for(left));
    };
    rejected("c=8192,r=1");
    rejected("c=" + to_string(vte_terminal_get_column_count(vte) + 1) + ",r=1");
    rejected("c=1,r=" + to_string(vte_terminal_get_row_count(vte) + 1));
    rejected("c=1,r=25");
    rejected("c=1,r=1,x=2");
    rejected("r=1,X=8192");
    for (auto shape : {"s=1,v=512,c=1", "s=512,v=1,r=1"}) {
        answers.clear();
        command(string("a=T,i=91,f=24,") + shape, string(512 * 4, 'A'));
        assert(answers == vector{KittyStatus::Unsupported} && wait_for(left));
    }
    MediaEvent broken;
    broken.id = 91;
    broken.kitty = true;
    broken.format = "png";
    broken.width = broken.height = 1;
    broken.bytes = {0};
    answers.clear();
    assert(canvas.render(std::move(broken), respond).empty());
    assert(answers == vector{KittyStatus::Invalid} && wait_for(left));
    command("a=t,i=91,f=24,s=2,v=1", "/wD/AP8A");
    assert(canvas.count() == 1 && wait_for([&] { return !magenta(view); }));
    feed("\033[3;5H");
    place("p=3");
    assert(wait_for(left));
    command("a=d,d=a");
    assert(canvas.count() == 1 && wait_for([&] { return !magenta(view); }));
    feed("\033[3;5H");
    place("p=4");
    assert(wait_for(left));
    command("a=d,d=A");
    assert(canvas.count() == 0 && wait_for([&] { return !magenta(view); }));
    gtk_window_destroy(window);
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
    placements();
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
    assert(blocks.back().output == "你好\n");
    send("stty size");
    auto expected = to_string(vte_terminal_get_row_count(t->vte)) + " " +
                    to_string(vte_terminal_get_column_count(t->vte));
    assert(blocks.back().output == expected + "\n");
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
    assert(blocks.back().output.ends_with("after\n"));
    send("printf '\\033_Ga=d,d=a;\\033\\\\'");
    assert(media_images(t->vte) == 0);
    assert(wait_for([&] { return !magenta(GTK_WIDGET(overlay)); }));
    if (!vte_terminal_get_enable_sixel(t->vte)) {
        ofstream(dir / "sixel") << "\033Pq#1;2;100;0;100!40~\033\\";
        send("cat sixel");
        assert(media_images(t->vte) == 1);
    }
    // Query the actual bridge via a private foreground PTY, with no external
    // files or media provider. The probe sample must not allocate a placement.
    auto count = media_images(t->vte);
    ofstream(dir / "probe.py") << R"PY(import os, select, termios, tty
fd=0
old=termios.tcgetattr(fd)
def query(keys, data, expected):
    os.write(1,b'\033_Ga=q,i=73,f=24,s=1,v=1'+keys+b';'+data+b'\033\\')
    ready = select.select([fd],[],[],1.0 if expected else 0.1)[0]
    assert (os.read(fd,128) if ready else b'')==expected
try:
    tty.setraw(fd)
    query(b'',b'/wAA',b'\033_Gi=73;OK\033\\')
    query(b',q=1',b'%',b'\033_Gi=73;EINVAL\033\\')
    query(b',q=1',b'/wAA',b'')
    query(b',q=2',b'%',b'')
    settings=termios.tcgetattr(fd)
    settings[3] |= termios.ECHO
    termios.tcsetattr(fd,termios.TCSANOW,settings)
    query(b'',b'/wAA',b'')
finally:
    termios.tcsetattr(fd,termios.TCSANOW,old)
print("query complete")
)PY";
    send("/usr/bin/python3 -I probe.py");
    assert(blocks.back().status == 0 && blocks.back().output == "query complete\n" &&
           media_images(t->vte) == count);

    ofstream(dir / "display.py") << R"PY(import os, select, termios, tty
fd=0
old=termios.tcgetattr(fd)
def request(keys, data=b'', expected=b''):
    os.write(1,b'\033_G'+keys+b';'+data+b'\033\\')
    answer=b''
    while select.select([fd],[],[],1.0 if expected and not answer.endswith(b'\033\\') else 0.06)[0]:
        part=os.read(fd,128)
        assert part and len(answer)<128
        answer+=part
    assert answer==expected, (keys,answer,expected)
try:
    tty.setraw(fd)
    base=b'a=T,i=7,f=24,s=1,v=1,c=1,r=1'
    request(base+b',m=1', b'/w')
    request(b'm=0', b'AA', b'\033_Gi=7;OK\033\\')
    request(base+b',p=8,m=1,q=1', b'/w')
    request(b'm=0', b'%%%', b'\033_Gi=7,p=8;EINVAL\033\\')
    request(base+b',p=8', b'/wAA', b'\033_Gi=7,p=8;OK\033\\')
    request(base+b',q=1', b'/wAA')
    request(base+b',q=2', b'bad')
    request(base+b',q=2', b'/wAA')
    request(b'a=T,t=f,i=8', b'ZmFrZQ==', b'\033_Gi=8;ENOTSUP\033\\')
    request(b'a=T,t=s,i=8,q=1', b'ZmFrZQ==', b'\033_Gi=8;ENOTSUP\033\\')
    request(b'a=T,i=8,f=24,s=1,v=1,c=8192,r=1', b'/wAA', b'\033_Gi=8;ENOTSUP\033\\')
    request(b'a=T,i=8,f=24,s=1,v=1,c=1,r=8192', b'/wAA', b'\033_Gi=8;ENOTSUP\033\\')
    request(b'a=T,i=8,t=f,q=2')
    request(b'a=T,t=f')
    request(b'a=T,i=8,i=9,t=f')
    request(b'a=d,d=I,i=7')
    # A split request cannot be answered after changing tty mode between chunks.
    settings=termios.tcgetattr(fd)
    settings[3] |= termios.ECHO
    termios.tcsetattr(fd,termios.TCSANOW,settings)
    request(base,b'%')
    request(base+b',m=1',b'/w')
    tty.setraw(fd)
    request(b'm=0',b'%%%')
finally:
    termios.tcsetattr(fd,termios.TCSANOW,old)
print("display complete")
)PY";
    send("/usr/bin/python3 -I display.py");
    if (blocks.back().status)
        cerr << blocks.back().output;
    assert(blocks.back().status == 0 && blocks.back().output.ends_with("display complete\n") &&
           media_images(t->vte) == count);
    // Simulate a late frame while readline owns the foreground again.
    // Readline also disables ICANON and ECHO, but it is not a graphics client.
    auto master = vte_pty_get_fd(media_pty(t->vte));
    assert(wait_for([&] {
        termios prompt{};
        return !tcgetattr(master, &prompt) && !(prompt.c_lflag & (ICANON | ECHO));
    }));
    int peer = ioctl(master, TIOCGPTPEER, O_NOCTTY | O_CLOEXEC | O_WRONLY);
    assert(peer >= 0);
    const string late = "\033_Ga=q,i=73,f=24,s=1,v=1;/wAA\033\\"
                        "\033_Ga=T,i=75,t=f;ZmFrZQ==\033\\late frame processed\r\n";
    assert(write(peer, late.data(), late.size()) == ssize_t(late.size()));
    close(peer);
    assert(wait_for([&] { return t->text().find("late frame processed") != string::npos; }));
    send("false");
    assert(blocks.back().command == "false" && blocks.back().status == 1);
    vte_terminal_feed_child(t->vte, "exit\r", -1);
    assert(wait_for([&] { return !t->alive(); }));
    gtk_window_destroy(w);
    t.reset();
    fs::remove_all(dir);
}
