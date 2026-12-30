#include "wallpaper.hpp"

#include <cstdint>
#include <iostream>
#include <set>
#include <string>

using namespace temper;

uint64_t frame(const std::string &name, double time, double x = -1, int width = 480, int height = 270) {
    auto surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
    auto cr = cairo_create(surface);
    draw_wallpaper(cr, name, width, height, time, x, height * .5);
    if (cairo_status(cr) != CAIRO_STATUS_SUCCESS)
        throw std::runtime_error("Cairo drawing failed");
    cairo_destroy(cr);
    cairo_surface_flush(surface);
    auto bytes = cairo_image_surface_get_data(surface);
    uint64_t hash = 0;
    for (int i = 0; i < cairo_image_surface_get_stride(surface) * height; ++i)
        hash = hash * 31 + bytes[i];
    cairo_surface_destroy(surface);
    return hash;
}

int main() {
    auto names = wallpaper_names();
    if (names.size() != 12 || names.front() != "aura" || names.back() != "orbit")
        return 1;
    if (!wallpaper_matches("aurora", "北极光") || !wallpaper_matches("aurora", "AuR") ||
        wallpaper_matches("rain", "winter") || !wallpaper_matches("sakura", "花"))
        return 1;
    std::set<uint64_t> hashes;
    for (auto &name : names) {
        uint64_t still = frame(name, 0);
        if (wallpaper_title(name).empty() || !hashes.insert(still).second || still != frame(name, 0) ||
            still == frame(name, 1)) {
            std::cerr << "Invalid scene " << name << '\n';
            return 1;
        }
        frame(name, 604800., 0, 1, 1);
        frame(name, 60., 12, 72, 320);
    }
    if (frame("winter", 0) != frame("unknown", 0) || frame("aura", 0) == frame("aura", 0, 120))
        return 1;
}
