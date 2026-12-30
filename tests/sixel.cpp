#include "sixel.hpp"
#include <cassert>
#include <cstdint>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <string>

using temper::decode_sixel;
using namespace std::string_literals;

namespace {
std::string wire(const std::string &payload) {
    return "\033P" + payload + "\033\\";
}

struct Picture {
    GdkPixbufLoader *loader = gdk_pixbuf_loader_new_with_type("png", nullptr);
    GdkPixbuf *image{};
    Picture(const std::string &data, unsigned w, unsigned h) {
        auto event = decode_sixel(wire(data));
        assert(event && event->kind == temper::MediaEvent::Kind::Image && event->display &&
               event->format == "png" && event->width == w && event->height == h);
        assert(!event->bytes.empty() && event->bytes.size() <= 4 * 1024 * 1024);
        assert(loader && gdk_pixbuf_loader_write(loader, event->bytes.data(), event->bytes.size(), nullptr));
        assert(gdk_pixbuf_loader_close(loader, nullptr));
        image = gdk_pixbuf_loader_get_pixbuf(loader);
        assert(image && gdk_pixbuf_get_width(image) == int(w) && gdk_pixbuf_get_height(image) == int(h));
    }
    ~Picture() { g_object_unref(loader); }
    std::uint32_t pixel(int x, int y) const {
        assert(x >= 0 && y >= 0 && x < gdk_pixbuf_get_width(image) && y < gdk_pixbuf_get_height(image));
        auto channels = gdk_pixbuf_get_n_channels(image);
        auto *rgba = gdk_pixbuf_get_pixels(image) + y * gdk_pixbuf_get_rowstride(image) + x * channels;
        return std::uint32_t(rgba[0]) << 24 | std::uint32_t(rgba[1]) << 16 | std::uint32_t(rgba[2]) << 8 |
               (channels == 4 ? rgba[3] : 255);
    }
};
} // namespace

int main() {
    // Repeats, a transparent background, graphics carriage return, a new
    // band, and independent palette registers. The image ends mid-band.
    Picture layers("0;1;0q\"1;1;3;10#0;2;100;0;0!2@$#1;2;0;100;0?A-\r\n#2;2;0;0;100C", 3, 10);
    assert(layers.pixel(0, 0) == 0xff0000ff && layers.pixel(1, 0) == 0xff0000ff);
    assert(layers.pixel(1, 1) == 0x00ff00ff && layers.pixel(1, 2) == 0);
    assert(layers.pixel(0, 8) == 0x0000ffff && layers.pixel(0, 9) == 0 && layers.pixel(2, 0) == 0);

    Picture dots("q#1@ACGO_#2~", 7, 6);
    for (int x = 0; x < 6; ++x)
        for (int y = 0; y < 6; ++y)
            assert(dots.pixel(x, y) == (x == y ? 0x3333ccffU : 0x000000ffU));
    assert(dots.pixel(6, 5) == 0xcc2121ff);
    Picture rows(";;q#255;2;50;50;50!3~-!2~-", 3, 12);
    assert(rows.pixel(2, 5) == 0x808080ff && rows.pixel(1, 11) == 0x808080ff && rows.pixel(2, 6) == 0xff);
    Picture overlay("0;2q\"1;1;2;1#1;2;100;0;0@@$#1;2;0;100;0?@", 2, 1);
    assert(overlay.pixel(0, 0) == 0xff0000ff && overlay.pixel(1, 0) == 0x00ff00ff);
    Picture hls("q#3;1;0;50;100@#4;1;120;50;100@#5;1;240;50;100@#6;1;180;50;100@", 4, 6);
    assert(hls.pixel(0, 0) == 0x0000ffff && hls.pixel(1, 0) == 0xff0000ff);
    assert(hls.pixel(2, 0) == 0x00ff00ff && hls.pixel(3, 0) == 0xffff00ff);
    Picture edge("q!8192~", 8192, 6);
    assert(edge.pixel(8191, 5) == 0xccccccff);

    for (auto raw : {""s, "\033Pq~"s, "q~\033\\"s, "\033Pq~\a"s, wire("q~") + wire("q~")})
        assert(!decode_sixel(raw));
    for (auto bad : {"q",
                     "0;3q~",
                     "0;0;0;0q~",
                     "$qm",
                     "+q6162",
                     "q\033[1m",
                     "q\030~",
                     "q\377",
                     "q!~",
                     "q!0~",
                     "q!65536~",
                     "q!8193~",
                     "q!8192~?",
                     "q!2-",
                     "q!2",
                     "q#256~",
                     "q#~",
                     "q#1;2;0;0~",
                     "q#1;2;101;0;0~",
                     "q#2;1;361;50;50~",
                     "q#1;3;1;2;3~",
                     "q\"1;1;8193;1~",
                     "q\"1;1;8192;513~",
                     "q\"1;1;1~",
                     "q~\"1;1;1;1",
                     "q\"1;1\"1;1~"})
        assert(!decode_sixel(wire(bad)));
    assert(!decode_sixel(wire("q" + std::string(1366, '-') + "~")));
    assert(!decode_sixel(wire("q" + std::string(4 * 1024 * 1024, ' ') + "~")));
    std::string repeat = "q";
    for (int i = 0; i < 400; ++i)
        repeat += "!8192~$";
    assert(!decode_sixel(wire(repeat)));
}
