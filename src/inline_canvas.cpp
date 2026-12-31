#include "inline_canvas.hpp"
#include "media_clip.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <deque>
#include <optional>
#include <unordered_map>

namespace temper {
namespace {
using namespace std;
template <class T> using Ref = shared_ptr<T>;

struct Placement {
    uint64_t serial{};
    unsigned id{}, rows{}, columns{}, x{}, y{}, w{}, h{}, offset_x{}, offset_y{};
    bool kitty{}, sized{};
    string label;
};

struct Picture {
    string format;
    unsigned id{}, width{}, height{};
    vector<Placement> placements;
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
    uint64_t serial{};
    string prefix;
    guint timer{};
    explicit State(VteTerminal *term, GtkOverlay *overlay) : vte(term), area(gtk_drawing_area_new()) {
        g_autofree auto *nonce = g_uuid_string_random();
        prefix = "temper-image://" + string(nonce) + "/";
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
    optional<Placement> resolve(const MediaEvent &event, unsigned width, unsigned height) {
        if (event.x >= width || event.y >= height)
            return {};
        Placement p;
        p.id = event.placement;
        p.kitty = event.kitty;
        p.x = event.x;
        p.y = event.y;
        p.w = event.crop_width ? event.crop_width : width - p.x;
        p.h = event.crop_height ? event.crop_height : height - p.y;
        p.offset_x = event.offset_x;
        p.offset_y = event.offset_y;
        if (p.w > width - p.x || p.h > height - p.y)
            return {};
        double cw = max(1L, vte_terminal_get_char_width(vte)),
               ch = max(1L, vte_terminal_get_char_height(vte));
        if (p.offset_x >= cw || p.offset_y >= ch)
            return {};
        auto terminal_cols = vte_terminal_get_column_count(vte),
             terminal_rows = vte_terminal_get_row_count(vte);
        auto cols = clamp<long>(terminal_cols, 1, 256);
        auto lines = clamp<long>(terminal_rows, 1, 24);
        double scale = min({1., (cols * cw - p.offset_x) / p.w, (lines * ch - p.offset_y) / p.h});
        if (event.columns || event.rows) {
            double sx = (double(event.columns) * cw - p.offset_x) / p.w;
            double sy = (double(event.rows) * ch - p.offset_y) / p.h;
            scale = event.columns && event.rows ? min(sx, sy) : max(sx, sy);
        }
        auto requested_cols = event.columns ? event.columns : ceil((scale * p.w + p.offset_x) / cw);
        auto requested_rows = event.rows ? event.rows : ceil((scale * p.h + p.offset_y) / ch);
        if (event.kitty && event.kind == MediaEvent::Kind::Image && (event.columns || event.rows)) {
            // Check the requested extent, including a one-axis aspect fit.
            // VTE consumes feed() asynchronously: its current cursor may still
            // precede a pending CR or CUP. Only the markers know the anchor.
            if (terminal_cols < 1 || terminal_rows < 1 || requested_cols > cols || requested_rows > lines)
                return {};
        }
        p.columns = clamp<double>(requested_cols, 1, cols);
        p.rows = clamp<double>(requested_rows, 1, lines);
        p.sized = event.columns && event.rows;
        return p;
    }

    string address(const Placement &p, unsigned row) const {
        return prefix + to_string(p.serial) + "/" + to_string(row);
    }

    // A nonbreaking space is a single visible cell to VTE. Mark each row
    // independently with a private OSC 8 URI so partially scrolled images
    // survive, while clearing the terminal erases the corresponding overlay.
    string markers(const Placement &p, bool move) const {
        string out;
        if (!move)
            out = "\0337";
        for (unsigned row = 0; row < p.rows; ++row) {
            if (!p.kitty)
                out += '\r';
            out += "\033]8;;" + address(p, row) + "\033\\";
            out += !p.kitty && !row ? p.label : "\xc2\xa0";
            out += "\033]8;;\033\\";
            if (p.kitty)
                out += '\b';
            if (row + 1 < p.rows)
                out += '\n';
        }
        if (!move)
            out += "\0338";
        else if (p.kitty)
            // Relative motion anchors to the exact column where this APC
            // completed, even if preceding text is still queued inside VTE.
            out += "\033[" + to_string(p.columns) + "C";
        else
            out += "\r\n";
        return out;
    }

    void remove(const MediaEvent &event) {
        erase_if(pictures, [&](auto &pic) {
            if (event.id && event.id != pic.id)
                return false;
            auto n = erase_if(pic.placements,
                              [&](auto &p) { return !event.placement || event.placement == p.id; });
            // Lowercase selectors retain reusable image data. Anonymous
            // uploads have no protocol handle to show them again.
            return pic.placements.empty() && (!pic.id || (event.free_data && (!event.placement || n)));
        });
    }

    void trim() {
        // Limit references independently of decoded images. Named placements
        // are replaced, anonymous placements can accumulate until this cap.
        size_t count = 0;
        for (auto &pic : pictures)
            count += pic.placements.size();
        if (count <= 64)
            return;
        auto old = ranges::min_element(pictures, {}, [](auto &pic) {
            return pic.placements.empty() ? UINT64_MAX : pic.placements.front().serial;
        });
        old->placements.erase(old->placements.begin());
        if (old->placements.empty() && !old->id)
            pictures.erase(old);
    }

    string add(MediaEvent event, const Reply &reply) {
        if (event.kind == MediaEvent::Kind::Query)
            return {};
        if (event.kind == MediaEvent::Kind::Error) {
            if (reply)
                reply(event, event.status);
            return {};
        }
        auto respond = [&](KittyStatus status) {
            if (reply && event.kind == MediaEvent::Kind::Image && event.kitty && event.display && event.id)
                reply(event, status);
        };
        if (area)
            gtk_widget_queue_draw(area);
        if (event.kind == MediaEvent::Kind::Delete) {
            remove(event);
            return {};
        }
        auto same = [&](auto &p) { return event.id && p.id == event.id; };
        auto found = ranges::find_if(pictures, same);
        bool upload = event.kind == MediaEvent::Kind::Image;
        if (!upload && found == pictures.end())
            return {};
        bool video = event.format == "mp4" || event.format == "webm";
        unsigned width = !upload ? found->width : video ? MediaClip::width : event.width;
        unsigned height = !upload ? found->height : video ? MediaClip::height : event.height;
        optional<Placement> placement;
        if (event.display) {
            placement = resolve(event, width, height);
            if (!placement) {
                respond(KittyStatus::Unsupported);
                return {};
            }
        } else if (!event.id) {
            return {}; // a transmit-only image with no reusable identifier
        }
        if (upload) {
            Picture pic;
            pic.id = event.id;
            pic.format = event.format;
            pic.width = width;
            pic.height = height;
            pic.pixels = size_t(width) * height;
            if (video) {
                pic.clip = MediaClip::open(event);
                if (!pic.clip)
                    return "[Video requires FFmpeg 7.1 or later]\r\n";
                if (ranges::count_if(pictures, [](auto &p) { return bool(p.clip); }) >= 2) {
                    auto old = ranges::find_if(pictures, [](auto &p) { return bool(p.clip); });
                    pictures.erase(old);
                }
            } else {
                pic.image = load(event);
                if (!pic.image) {
                    respond(KittyStatus::Invalid);
                    return event.kitty ? "" : "[Invalid inline image]\r\n";
                }
                respond(KittyStatus::Ok);
                if (!gdk_pixbuf_animation_is_static_image(pic.image.get())) {
                    erase_if(pictures, [](auto &p) { return bool(p.animation); });
                    pic.animation.reset(gdk_pixbuf_animation_get_iter(pic.image.get(), nullptr),
                                        g_object_unref);
                }
            }
            // Commit only after validating both the placement and the new
            // decoder. A failed replacement must leave the old image intact.
            erase_if(pictures, same);
            size_t total = pic.pixels;
            for (auto &old : pictures)
                total += old.pixels;
            while (!pictures.empty() && (pictures.size() >= 16 || total > 8 * 1024 * 1024)) {
                total -= pictures.front().pixels;
                pictures.pop_front();
            }
            pictures.emplace_back(std::move(pic));
            found = prev(pictures.end());
            if (!event.display)
                return {};
        }
        if (found->animation || found->clip)
            animate();
        if (placement->id)
            erase_if(found->placements, [&](auto &p) { return p.id == placement->id; });
        placement->serial = ++serial;
        if (!event.kitty)
            placement->label = "[" + found->format + " #" + to_string(serial) + "]";
        auto out = markers(*placement, event.move_cursor);
        found->placements.push_back(std::move(*placement));
        trim();
        return out;
    }

    void draw(cairo_t *cr, Picture &pic, const Placement &p, double x, double y, double cw, double ch) {
        auto *frame = pic.frame();
        if (!frame)
            return;
        double box_w = p.columns * cw - p.offset_x, box_h = p.rows * ch - p.offset_y;
        if (box_w <= 0 || box_h <= 0)
            return;
        double sx = box_w / p.w, sy = box_h / p.h;
        if (!p.kitty || !p.sized)
            sx = sy = min(sx, sy);
        cairo_save(cr);
        cairo_translate(cr, x, y);
        if (!p.kitty) {
            GdkRGBA bg{};
            vte_terminal_get_color_background_for_draw(vte, &bg);
            cairo_set_source_rgb(cr, bg.red, bg.green, bg.blue);
            cairo_rectangle(cr, 0, 0, max(box_w, double(p.label.size() * cw)), box_h);
            cairo_fill(cr);
        }
        cairo_translate(cr, p.offset_x, p.offset_y + (p.kitty ? 0 : (box_h - sy * p.h) / 2));
        cairo_scale(cr, sx, sy);
        // Clamp filtering to the selected crop, so scaling an icon from a
        // sprite sheet cannot sample adjacent pixels outside the selection.
        g_autoptr(GdkPixbuf) crop = gdk_pixbuf_new_subpixbuf(frame, p.x, p.y, p.w, p.h);
        gdk_cairo_set_source_pixbuf(cr, crop, 0, 0);
        cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
        cairo_rectangle(cr, 0, 0, p.w, p.h);
        cairo_fill(cr);
        cairo_restore(cr);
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
        struct Hit {
            Picture *pic;
            Placement *placement;
            double x{}, y{};
            unsigned rows{};
        };
        unordered_map<uint64_t, Hit> hits;
        for (auto &pic : pictures)
            for (auto &p : pic.placements)
                hits.emplace(p.serial, Hit{&pic, &p});
        if (hits.empty())
            return;
        auto probe = [&](string_view uri, double x, double y) {
            if (!uri.starts_with(prefix))
                return;
            uri.remove_prefix(prefix.size());
            const auto *end = uri.data() + uri.size();
            uint64_t serial{};
            auto id = from_chars(uri.data(), end, serial);
            if (id.ec != errc{} || id.ptr == end || *id.ptr != '/')
                return;
            unsigned row{};
            auto index = from_chars(id.ptr + 1, end, row);
            auto item = hits.find(serial);
            if (item == hits.end() || index.ec != errc{} || index.ptr != end ||
                row >= item->second.placement->rows)
                return;
            auto &hit = item->second;
            y -= row * ch;
            if (!hit.rows) {
                hit.x = x;
                hit.y = y;
            }
            if (x == hit.x && y == hit.y)
                hit.rows |= 1u << row; // up to 24 rows per placement
        };
        // Probe only plausible cells, and require the nonce-backed URI even
        // for a matching human-readable label printed by a process.
        auto cols = clamp<long>(vte_terminal_get_column_count(vte), 1, 1024);
        unsigned probes = 0;
        for (long row = top; row < top + visible && probes < 4096; ++row) {
            g_autofree char *text =
                vte_terminal_get_text_range_format(vte, VTE_FORMAT_TEXT, row, 0, row, cols - 1, nullptr);
            if (!text || (*text != '[' && !strstr(text, "\xc2\xa0")))
                continue;
            long col = 0;
            for (auto *c = text; *c && col < cols && probes < 4096; c = g_utf8_next_char(c)) {
                auto glyph = g_utf8_get_char(c);
                if ((!col && glyph == '[') || glyph == 0xa0) {
                    ++probes;
                    double x = col * cw, y = (row - top) * ch;
                    g_autofree char *uri = vte_terminal_check_hyperlink_at(vte, x + cw * .5, y + ch * .5);
                    if (uri)
                        probe(uri, x, y);
                }
                if (!g_unichar_iszerowidth(glyph))
                    col += g_unichar_iswide(glyph) ? 2 : 1;
            }
        }
        // Clip each picture to rows whose markers survived. Draw each
        // placement just once, even if VTE has erased part of the image.
        vector<Hit> ordered;
        for (auto &[_, hit] : hits)
            if (hit.rows)
                ordered.push_back(hit);
        ranges::sort(ordered, {}, [](auto &hit) { return hit.placement->serial; });
        for (auto &hit : ordered) {
            cairo_save(cr);
            for (unsigned r = 0; r < hit.placement->rows; ++r)
                if (hit.rows & (1u << r))
                    cairo_rectangle(cr, left + hit.x, top_padding + hit.y + r * ch, content_width, ch);
            cairo_clip(cr);
            draw(cr, *hit.pic, *hit.placement, left + hit.x, top_padding + hit.y, cw, ch);
            cairo_restore(cr);
        }
    }
};
InlineCanvas::InlineCanvas(VteTerminal *vte, GtkOverlay *overlay)
    : state(std::make_unique<State>(vte, overlay)) {
}
InlineCanvas::~InlineCanvas() = default;
std::string InlineCanvas::render(MediaEvent event, const Reply &reply) {
    return state->add(std::move(event), reply);
}
bool InlineCanvas::probe(const MediaEvent &event) {
    return event.kind == MediaEvent::Kind::Query && bool(load(event));
}
size_t InlineCanvas::count() const {
    return state->pictures.size();
}
} // namespace temper
