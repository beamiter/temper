#include "preview_document.hpp"
#include <cairo-pdf.h>
#include <cassert>
#include <cerrno>
#include <stdexcept>
#include <sys/wait.h>
#include <unistd.h>

namespace {
using namespace temper::local::document;

// No file paths, fonts or external fixtures. Each page has both a distinctive
// aspect ratio and a solid color, so a stale rendering cannot pass on metadata.
std::string sample() {
    std::string bytes;
    auto *surface = cairo_pdf_surface_create_for_stream(
        [](void *out, const unsigned char *data, unsigned n) {
            static_cast<std::string *>(out)->append(reinterpret_cast<const char *>(data), n);
            return CAIRO_STATUS_SUCCESS;
        },
        &bytes, 400, 200);
    auto *cr = cairo_create(surface);
    cairo_set_source_rgb(cr, 1, 0, 0);
    cairo_paint(cr);
    cairo_show_page(cr);
    cairo_pdf_surface_set_size(surface, 200, 400);
    cairo_set_source_rgb(cr, 0, 0, 1);
    cairo_paint(cr);
    cairo_show_page(cr);
    cairo_destroy(cr);
    cairo_surface_finish(surface);
    assert(cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS);
    cairo_surface_destroy(surface);
    return bytes;
}

void check(const Page &page, unsigned n) {
    assert(page.label == "PDF" && page.text.empty() && !page.truncated);
    assert(page.number == n && page.pages == 2 && page.image);
    auto *image = page.image.get();
    int w = gdk_pixbuf_get_width(image), h = gdk_pixbuf_get_height(image);
    assert(w == (n == 1 ? 1600 : 800) && h == (n == 1 ? 800 : 1600));
    const auto *p = gdk_pixbuf_read_pixels(image) + h / 2 * gdk_pixbuf_get_rowstride(image) +
                    w / 2 * gdk_pixbuf_get_n_channels(image);
    assert(p[0] == (n == 1 ? 255 : 0) && p[1] == 0 && p[2] == (n == 1 ? 0 : 255));
}

void reject(std::string_view bytes, std::string_view hint) {
    try {
        pdf(bytes, 7);
        assert(false);
    } catch (const std::runtime_error &error) {
        std::string_view message = error.what();
        assert(message.find(hint) != std::string_view::npos &&
               message.find("private") == std::string_view::npos);
    }
}
} // namespace

int main() {
    reject("", "PDF");
    reject("private", "PDF");
    auto bytes = sample();
    if (access("/usr/bin/pdfinfo", X_OK) || access("/usr/bin/pdftoppm", X_OK)) {
        reject(bytes, "poppler-utils");
        return 0;
    }
    check(pdf(bytes, 1), 1);
    check(pdf(bytes, 2), 2);
    check(pdf(bytes, 3), 1);
    reject("%PDF-1.4\nprivate\n%%EOF", "PDF");
    int status{};
    assert(waitpid(-1, &status, WNOHANG) == -1 && errno == ECHILD);
}
