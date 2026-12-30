#pragma once
#include "media_parser.hpp"
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <memory>
namespace temper {
class MediaClip : public std::enable_shared_from_this<MediaClip> {
  public:
    static constexpr int width = 640, height = 360;
    static std::shared_ptr<MediaClip> open(const MediaEvent &);
    ~MediaClip();
    GdkPixbuf *frame() const { return current.get(); }
    bool playing() const { return child != nullptr; }

  private:
    void read_frame();
    void stop();
    std::shared_ptr<GdkPixbuf> current;
    GSubprocess *child{};
    GCancellable *cancel = g_cancellable_new();
    guint timer{};
};
} // namespace temper
