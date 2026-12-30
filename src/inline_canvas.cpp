#include "inline_canvas.hpp"
#include "media_clip.hpp"
#include <algorithm>
#include <cmath>
#include <deque>

namespace temper {
namespace {
using namespace std;
template <class T> using Ref = shared_ptr<T>;

struct Picture {
    string marker, format;
    unsigned id{}, rows{}, columns{};
    size_t pixels{};
    Ref<GdkPixbufAnimation> image;
    Ref<GdkPixbufAnimationIter> animation;
    Ref<MediaClip> clip;

    GdkPixbuf *frame() {
        if (clip)
            return clip->frame();
        if (animation) {
            gdk_pixbuf_animation_iter_advance(animation.get(), nullptr);
            return gdk_pixbuf_animation_iter_get_pixbuf(animation.get());
        }
        return gdk_pixbuf_animation_get_static_image(image.get());
    }
};

Ref<GdkPixbufAnimation> load(const MediaEvent &event) {
    if (event.format != "png" && event.format != "jpeg" && event.format != "gif")
        return {};
    if (!event.width || !event.height || uint64_t(event.width) * event.height > 4 * 1024 * 1024)
        return {};
    g_autoptr(GdkPixbufLoader) loader = gdk_pixbuf_loader_new_with_type(event.format.c_str(), nullptr);
    if (!loader)
        return {};
    g_signal_connect(loader, "size-prepared",
                     G_CALLBACK(+[](GdkPixbufLoader *loader, int w, int h, gpointer data) {
                         auto *event = static_cast<const MediaEvent *>(data);
                         if (w != int(event->width) || h != int(event->height))
                             gdk_pixbuf_loader_set_size(loader, 1, 1);
                     }),
                     const_cast<MediaEvent *>(&event));
    bool wrote = gdk_pixbuf_loader_write(loader, event.bytes.data(), event.bytes.size(), nullptr);
    if (!gdk_pixbuf_loader_close(loader, nullptr) || !wrote)
        return {};
    auto *animation = gdk_pixbuf_loader_get_animation(loader);
    if (!animation || gdk_pixbuf_animation_get_width(animation) != int(event.width) ||
        gdk_pixbuf_animation_get_height(animation) != int(event.height))
        return {};
    return {GDK_PIXBUF_ANIMATION(g_object_ref(animation)), g_object_unref};
}
} // namespace

struct InlineCanvas::State {
    VteTerminal *vte;
    GtkWidget *area;
    deque<Picture> pictures;
    unsigned serial{};
    guint timer{};
    explicit State(VteTerminal *term, GtkOverlay *overlay) : vte(term), area(gtk_drawing_area_new()) {
        gtk_widget_set_can_target(area, false);
        gtk_widget_set_hexpand(area, true);
        gtk_widget_set_vexpand(area, true);
        gtk_overlay_add_overlay(overlay, area);
        g_object_add_weak_pointer(G_OBJECT(area), reinterpret_cast<gpointer *>(&area));
        gtk_drawing_area_set_draw_func(
            GTK_DRAWING_AREA(area),
            [](GtkDrawingArea *, cairo_t *ctx, int w, int h, gpointer p) {
                static_cast<State *>(p)->paint(ctx, w, h);
            },
            this, nullptr);
        g_signal_connect_object(vte, "contents-changed", G_CALLBACK(gtk_widget_queue_draw), area,
                                G_CONNECT_SWAPPED);
        auto *scroll = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(vte));
        if (scroll)
            g_signal_connect_object(scroll, "value-changed", G_CALLBACK(gtk_widget_queue_draw), area,
                                    G_CONNECT_SWAPPED);
    }
    ~State() {
        if (timer)
            g_source_remove(timer);
        if (area) {
            gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(area), nullptr, nullptr, nullptr);
            g_object_remove_weak_pointer(G_OBJECT(area), reinterpret_cast<gpointer *>(&area));
        }
    }
    void animate() {
        if (timer)
            return;
        timer = g_timeout_add(
            50,
            [](gpointer data) -> gboolean {
                auto *s = static_cast<State *>(data);
                if (!s->area || !ranges::any_of(s->pictures, [](const auto &p) {
                        return p.animation || (p.clip && p.clip->playing());
                    })) {
                    if (s->area)
                        gtk_widget_queue_draw(s->area);
                    s->timer = 0;
                    return G_SOURCE_REMOVE;
                }
                if (gtk_widget_get_mapped(s->area))
                    gtk_widget_queue_draw(s->area);
                return G_SOURCE_CONTINUE;
            },
            this);
    }
    string add(MediaEvent event) {
        if (area)
            gtk_widget_queue_draw(area);
        auto same = [&](auto &p) { return p.id == event.id; };
        if (event.kind == MediaEvent::Kind::Delete) {
            if (!event.id)
                pictures.clear();
            else
                erase_if(pictures, same);
            return {};
        }
        if (event.kind == MediaEvent::Kind::Image) {
            Picture pic;
            pic.id = event.id;
            pic.format = event.format;
            if (event.format == "mp4" || event.format == "webm") {
                if (ranges::count_if(pictures, [](auto &p) { return bool(p.clip); }) >= 2) {
                    auto old = ranges::find_if(pictures, [](auto &p) { return bool(p.clip); });
                    pictures.erase(old);
                }
                pic.clip = MediaClip::open(event);
                if (!pic.clip)
                    return "[Video requires FFmpeg 7.1 or later]\r\n";
                pic.pixels = MediaClip::width * MediaClip::height;
            } else {
                pic.image = load(event);
                if (!pic.image)
                    return "[Invalid inline image]\r\n";
                pic.pixels = event.width * event.height;
                if (!gdk_pixbuf_animation_is_static_image(pic.image.get())) {
                    // Limit concurrent animated canvases independently from stills.
                    erase_if(pictures, [](auto &p) { return bool(p.animation); });
                    pic.animation.reset(gdk_pixbuf_animation_get_iter(pic.image.get(), nullptr),
                                        g_object_unref);
                }
            }
            if (event.id)
                erase_if(pictures, same);
            size_t total = pic.pixels;
            for (auto &old : pictures)
                total += old.pixels;
            while (!pictures.empty() && (pictures.size() >= 16 || total > 8 * 1024 * 1024)) {
                total -= pictures.front().pixels;
                pictures.pop_front();
            }
            pictures.emplace_back(std::move(pic));
            if (!event.display)
                return {};
        }
        auto found = event.id           ? ranges::find_if(pictures, same)
                     : pictures.empty() ? pictures.end()
                                        : prev(pictures.end());
        if (found == pictures.end())
            return {};
        auto &pic = *found;
        if (pic.animation || pic.clip)
            animate();
        int width = pic.clip ? MediaClip::width : gdk_pixbuf_animation_get_width(pic.image.get());
        int height = pic.clip ? MediaClip::height : gdk_pixbuf_animation_get_height(pic.image.get());
        double cw = max(1L, vte_terminal_get_char_width(vte)),
               ch = max(1L, vte_terminal_get_char_height(vte));
        auto cols = clamp<long>(vte_terminal_get_column_count(vte) - 1, 1, 256);
        auto lines = clamp<long>(vte_terminal_get_row_count(vte) - 2, 1, 24);
        double ratio = min({1., cols * cw / width, lines * ch / height});
        pic.columns = clamp<unsigned>(event.columns ? event.columns : ceil(ratio * width / cw), 1, cols);
        pic.rows = clamp<unsigned>(event.rows ? event.rows : ceil(ratio * height / ch), 1, lines);
        // The text placeholder also gives selection, scrollback, snapshots
        // and exports a useful representation without storing any media bytes.
        pic.marker = "[" + pic.format + " #" + to_string(++serial) + "]";
        string out = "\r" + pic.marker;
        if (event.move_cursor) {
            for (unsigned i = 0; i < pic.rows; ++i)
                out += "\r\n";
        } else {
            out = "\0337" + out + "\0338";
        }
        return out;
    }

    void paint(cairo_t *cr, int width, int height) {
        if (pictures.empty() || !gtk_widget_get_mapped(GTK_WIDGET(vte)))
            return;
        auto *a = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(vte));
        if (!a)
            return;
        long top = long(gtk_adjustment_get_value(a));
        auto cw = vte_terminal_get_char_width(vte), ch = vte_terminal_get_char_height(vte);
        if (cw < 1 || ch < 1)
            return;
        auto visible = clamp<long>(vte_terminal_get_row_count(vte), 1, 512);
        graphene_point_t origin{}, point{};
        if (!area || !gtk_widget_compute_point(GTK_WIDGET(vte), area, &origin, &point))
            return;
        const double left = point.x, top_padding = point.y;
        const double content_width = min(width, gtk_widget_get_width(GTK_WIDGET(vte)));
        cairo_rectangle(cr, left, top_padding, content_width,
                        min(height, gtk_widget_get_height(GTK_WIDGET(vte))));
        cairo_clip(cr);
        for (long row = max(0L, top - 23); row < top + visible; ++row) {
            g_autofree char *text =
                vte_terminal_get_text_range_format(vte, VTE_FORMAT_TEXT, row, 0, row, 32, nullptr);
            if (!text || text[0] != '[')
                continue;
            for (auto &pic : pictures) {
                if (pic.marker.empty() || !g_str_has_prefix(text, pic.marker.c_str()) ||
                    row + pic.rows <= top)
                    continue;
                auto *frame = pic.frame();
                if (!frame)
                    continue;
                const double box_w = min<double>(content_width, pic.columns * cw), box_h = pic.rows * ch;
                double w = gdk_pixbuf_get_width(frame), h = gdk_pixbuf_get_height(frame);
                double scale = min(box_w / w, box_h / h);
                if (scale <= 0)
                    continue;
                cairo_save(cr);
                cairo_translate(cr, left, top_padding + (row - top) * ch);
                GdkRGBA bg{};
                vte_terminal_get_color_background_for_draw(vte, &bg);
                cairo_set_source_rgb(cr, bg.red, bg.green, bg.blue);
                cairo_rectangle(cr, 0, 0, max(box_w, double(pic.marker.size() * cw)), box_h);
                cairo_fill(cr);
                cairo_translate(cr, 0, (box_h - h * scale) / 2);
                cairo_scale(cr, scale, scale);
                gdk_cairo_set_source_pixbuf(cr, frame, 0, 0);
                cairo_rectangle(cr, 0, 0, w, h);
                cairo_fill(cr);
                cairo_restore(cr);
            }
        }
    }
};
InlineCanvas::InlineCanvas(VteTerminal *vte, GtkOverlay *overlay)
    : state(std::make_unique<State>(vte, overlay)) {
}
InlineCanvas::~InlineCanvas() = default;
std::string InlineCanvas::render(MediaEvent event) {
    return state->add(std::move(event));
}
size_t InlineCanvas::count() const {
    return state->pictures.size();
}
} // namespace temper
