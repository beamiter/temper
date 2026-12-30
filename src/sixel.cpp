#include "sixel.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <gdk-pixbuf/gdk-pixbuf.h>

namespace temper {
namespace {
using View = std::string_view;
using Color = std::array<unsigned char, 4>;
constexpr unsigned max_side = 8192;
constexpr unsigned max_pixels = 4 * 1024 * 1024;
constexpr std::size_t max_bytes = 4 * 1024 * 1024;

Color rgb(unsigned r, unsigned g, unsigned b) {
    auto byte = [](unsigned percent) { return static_cast<unsigned char>((percent * 255 + 50) / 100); };
    return {byte(r), byte(g), byte(b), 255};
}

// DEC HLS starts at blue, with red at 120° and green at 240°.
Color hls(unsigned hue, unsigned lightness, unsigned saturation) {
    const double h = ((hue + 240) % 360) / 30., l = lightness / 100.;
    const double a = saturation / 100. * std::min(l, 1 - l);
    auto channel = [&](double offset) {
        double k = std::fmod(h + offset, 12.);
        double value = l - a * std::clamp(std::min(k - 3, 9 - k), -1., 1.);
        return static_cast<unsigned char>(std::lround(255 * value));
    };
    return {channel(0), channel(8), channel(4), 255};
}

auto palette() {
    // VT340's 16 standard registers, then the 6x6x6 cube and grayscale ramp.
    std::array<Color, 256> colors{
        rgb(0, 0, 0),    rgb(20, 20, 80), rgb(80, 13, 13), rgb(20, 80, 20), rgb(80, 20, 80), rgb(20, 80, 80),
        rgb(80, 80, 20), rgb(53, 53, 53), rgb(26, 26, 26), rgb(33, 33, 60), rgb(60, 26, 26), rgb(33, 60, 33),
        rgb(60, 33, 60), rgb(33, 60, 60), rgb(60, 60, 33), rgb(80, 80, 80),
    };
    constexpr unsigned char steps[]{0, 95, 135, 175, 215, 255};
    for (unsigned i = 0; i < 216; ++i)
        colors[16 + i] = {steps[i / 36], steps[(i / 6) % 6], steps[i % 6], 255};
    for (unsigned i = 0; i < 24; ++i) {
        auto v = static_cast<unsigned char>(8 + i * 10);
        colors[232 + i] = {v, v, v, 255};
    }
    return colors;
}

bool take(View &s, char c) {
    if (!s.starts_with(c))
        return false;
    s.remove_prefix(1);
    return true;
}

bool number(View &s, unsigned &value, bool optional = false) {
    value = 0;
    unsigned digits = 0;
    while (!s.empty() && s.front() >= '0' && s.front() <= '9') {
        if (++digits > 5)
            return false;
        value = value * 10 + unsigned(s.front() - '0');
        s.remove_prefix(1);
    }
    return (digits || optional) && value <= 65535;
}

bool parameter(View &s, unsigned &value) {
    return take(s, ';') && number(s, value);
}

struct Size {
    unsigned width{}, height{};
    bool valid() const {
        return width && height && width <= max_side && height <= max_side && width <= max_pixels / height;
    }
};

// Parse twice. Preflight caps the canvas and work before allocating anything
// proportional to the raster. Painting never needs to reallocate on a new band.
bool raster(View s, Size &size, GdkPixbuf *image) {
    auto colors = palette();
    unsigned ink = 15, x = 0, y = 0, specified_height = 0;
    unsigned dots_left = 4 * max_pixels;
    bool attributes = false, data = false;
    auto *pixels = image ? gdk_pixbuf_get_pixels(image) : nullptr;
    int stride = image ? gdk_pixbuf_get_rowstride(image) : 0;
    while (!s.empty()) {
        if (take(s, '$')) {
            x = 0;
        } else if (take(s, '-')) {
            if (y >= max_side)
                return false;
            x = 0;
            y += 6;
        } else if (take(s, '"')) {
            // Pan/Pad are display aspect hints. Preserve sample dimensions
            // in the PNG, including any declared unpainted right/bottom edge.
            unsigned pan, pad;
            if (data || attributes || !number(s, pan) || !parameter(s, pad))
                return false;
            attributes = true;
            if (s.starts_with(';')) {
                if (!parameter(s, size.width) || !parameter(s, specified_height))
                    return false;
                size.height = specified_height;
                if (size.width > max_side || size.height > max_side || size.width * size.height > max_pixels)
                    return false;
            }
        } else if (take(s, '#')) {
            if (!number(s, ink) || ink >= colors.size())
                return false;
            if (s.starts_with(';')) {
                unsigned mode, a, b, c;
                if (!parameter(s, mode) || !parameter(s, a) || !parameter(s, b) || !parameter(s, c) ||
                    b > 100 || c > 100)
                    return false;
                if (mode == 2 && a <= 100)
                    colors[ink] = rgb(a, b, c);
                else if (mode == 1 && a <= 360)
                    colors[ink] = hls(a, b, c);
                else
                    return false;
            }
        } else if (take(s, '\r') || take(s, '\n') || take(s, '\t') || take(s, ' ')) {
            continue;
        } else {
            unsigned run = 1;
            if (take(s, '!') && (!number(s, run) || !run))
                return false;
            if (s.empty() || s.front() < '?' || s.front() > '~' || run > max_side - x || y >= max_side)
                return false;
            data = true;
            unsigned mask = unsigned(s.front() - '?');
            s.remove_prefix(1);
            size.width = std::max(size.width, x + run);
            // A short declared final band need not be rounded up to a
            // multiple of six. Higher set bits still extend the raster.
            size.height = std::max(size.height, y + (specified_height ? std::bit_width(mask) : 6u));
            unsigned dots = run * std::popcount(mask);
            if (!size.valid() || dots > dots_left)
                return false;
            dots_left -= dots;
            if (pixels) {
                for (unsigned bit = 0; mask; ++bit, mask >>= 1) {
                    if (!(mask & 1u))
                        continue;
                    auto *row = pixels + (y + bit) * stride + x * 4;
                    for (unsigned i = 0; i < run; ++i)
                        std::memcpy(row + i * 4, colors[ink].data(), 4);
                }
            }
            x += run;
        }
    }
    return data;
}

gboolean save(const gchar *chunk, gsize length, GError **error, gpointer user) {
    auto &bytes = static_cast<MediaEvent *>(user)->bytes;
    if (length > max_bytes - bytes.size()) {
        g_set_error_literal(error, GDK_PIXBUF_ERROR, GDK_PIXBUF_ERROR_FAILED, "SIXEL PNG exceeds size limit");
        return false;
    }
    bytes.insert(bytes.end(), chunk, chunk + length);
    return true;
}
} // namespace

std::optional<MediaEvent> decode_sixel(View sequence) {
    if (sequence.size() > max_bytes || !sequence.starts_with("\033P") || !sequence.ends_with("\033\\"))
        return {};
    auto s = sequence.substr(2, sequence.size() - 4);
    unsigned aspect, background = 0, grid;
    if (!number(s, aspect, true) ||
        (take(s, ';') && (!number(s, background, true) || (take(s, ';') && !number(s, grid, true)))) ||
        background > 2 || !take(s, 'q'))
        return {};
    Size size;
    if (!raster(s, size, nullptr))
        return {};
    g_autoptr(GdkPixbuf) image = gdk_pixbuf_new(GDK_COLORSPACE_RGB, true, 8, size.width, size.height);
    if (!image)
        return {};
    gdk_pixbuf_fill(image, background == 1 ? 0x00000000 : 0x000000ff);
    Size painted;
    if (!raster(s, painted, image))
        return {};
    MediaEvent event;
    event.width = size.width;
    event.height = size.height;
    event.format = "png";
    if (!gdk_pixbuf_save_to_callback(image, save, &event, "png", nullptr, "compression", "3", nullptr))
        return {};
    return event;
}
} // namespace temper
