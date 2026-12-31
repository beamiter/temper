#pragma once
#include <functional>
#include <gtk/gtk.h>
#include <iterator>
#include <memory>
#include <string>

namespace temper::local {
class PreviewImage {
  public:
    GtkWidget *tools{}, *scroll{};
    PreviewImage() = default;
    PreviewImage(const PreviewImage &) = delete;
    PreviewImage &operator=(const PreviewImage &) = delete;
    void build(std::function<void(const std::string &)> status);
    void set(GdkPixbuf *image);
    bool key(guint key, GdkModifierType mod);

  private:
    std::function<void(const std::string &)> report;
    std::unique_ptr<GdkTexture, decltype(&g_object_unref)> texture{nullptr, g_object_unref};
    static constexpr unsigned levels[] = {0, 25, 50, 75, 100, 125, 150, 200, 400};
    GtkWidget *picture{}, *presets[std::size(levels)]{};
    unsigned level{};
    double drag_x{}, drag_y{};
    bool moved{};
    void zoom(unsigned index);
    void step(bool in);
};
} // namespace temper::local
