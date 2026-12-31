#include "clipboard_text.hpp"
#include <algorithm>
#include <cstring>
#include <memory>
#include <utility>

namespace temper {
namespace {
using namespace std;
using Done = function<void(optional<string>)>;
constexpr size_t limit = 1024 * 1024;

// One pending GDK/GIO callback owns the reader at a time. A cancellation
// source also releases the client's callback on its original main context
// even when a remote selection owner is slow to answer.
struct Reader {
    Done done;
    string text;
    GCancellable *cancel = nullptr;
    GSource *watch = nullptr;
    GInputStream *stream = nullptr;

    Reader(GCancellable *token, Done callback) : done(std::move(callback)) {
        if (!token)
            return;
        cancel = G_CANCELLABLE(g_object_ref(token));
        watch = g_cancellable_source_new(cancel);
        g_source_set_callback(watch, G_SOURCE_FUNC(cancelled), this, nullptr);
        g_source_attach(watch, g_main_context_get_thread_default());
    }
    ~Reader() {
        if (watch) {
            g_source_destroy(watch);
            g_source_unref(watch);
        }
        g_clear_object(&cancel);
        if (stream) {
            g_input_stream_close_async(stream, G_PRIORITY_DEFAULT, nullptr, nullptr, nullptr);
            g_object_unref(stream);
        }
    }
    void finish(optional<string> result = {}) {
        if (auto deliver = exchange(done, {})) {
            string{}.swap(text);
            deliver(g_cancellable_is_cancelled(cancel) ? nullopt : std::move(result));
        }
    }
    static gboolean cancelled(GCancellable *, gpointer data) {
        static_cast<Reader *>(data)->finish();
        return G_SOURCE_REMOVE;
    }
    static void opened(GObject *source, GAsyncResult *result, gpointer data) {
        unique_ptr<Reader> self(static_cast<Reader *>(data));
        self->stream = gdk_clipboard_read_finish(GDK_CLIPBOARD(source), result, nullptr, nullptr);
        if (!self->stream || !self->done || g_cancellable_is_cancelled(self->cancel))
            return self->finish();
        self.release()->next();
    }
    void next() {
        // On X11, GDK may still be completing the previous INCR transfer
        // when its callback runs. Never reenter the selection stream here.
        g_autoptr(GSource) idle = g_idle_source_new();
        g_source_set_priority(idle, G_PRIORITY_DEFAULT);
        g_source_set_callback(idle, read_next, this, nullptr);
        g_source_attach(idle, g_main_context_get_thread_default());
    }
    static gboolean read_next(gpointer data) {
        auto *self = static_cast<Reader *>(data);
        if (!self->done || g_cancellable_is_cancelled(self->cancel)) {
            self->finish();
            delete self;
            return G_SOURCE_REMOVE;
        }
        // One lookahead byte distinguishes an exact-limit payload from a prefix.
        auto size = min<size_t>(16384, limit - self->text.size() + 1);
        g_input_stream_read_bytes_async(self->stream, size, G_PRIORITY_DEFAULT, self->cancel, received, self);
        return G_SOURCE_REMOVE;
    }
    static void received(GObject *source, GAsyncResult *result, gpointer data) {
        unique_ptr<Reader> self(static_cast<Reader *>(data));
        g_autoptr(GBytes) bytes = g_input_stream_read_bytes_finish(G_INPUT_STREAM(source), result, nullptr);
        if (!bytes || !self->done || g_cancellable_is_cancelled(self->cancel))
            return self->finish();
        gsize size = 0;
        auto *part = static_cast<const char *>(g_bytes_get_data(bytes, &size));
        auto &text = self->text;
        if (!size) {
            // A character may span reads. Validate the complete bounded value.
            if (!g_utf8_validate(text.data(), text.size(), nullptr))
                return self->finish();
            return self->finish(std::move(text));
        }
        if (size > limit - text.size() || memchr(part, '\0', size))
            return self->finish();
        text.append(part, size);
        self.release()->next();
    }
};
} // namespace

void read_clipboard_text(GdkClipboard *clipboard, GCancellable *cancel, Done done) {
    // GTK also serializes its local G_TYPE_STRING provider to the first type.
    static const char *types[] = {"text/plain;charset=utf-8",
                                  "text/plain;charset=UTF-8",
                                  "text/plain; charset=utf-8",
                                  "text/plain; charset=UTF-8",
                                  "text/plain;charset=utf8",
                                  "text/plain; charset=utf8",
                                  "UTF8_STRING",
                                  "text/plain",
                                  "TEXT",
                                  "STRING",
                                  nullptr};
    // Some providers choose in their own order. Request only the preferred
    // advertised spelling when GTK already knows the selection's targets.
    gsize count = 0;
    auto formats = gdk_content_formats_get_mime_types(gdk_clipboard_get_formats(clipboard), &count);
    const char *choice[] = {nullptr, nullptr};
    for (auto *type : types) {
        if (!type || choice[0])
            break;
        for (gsize i = 0; i < count; ++i)
            if (!g_ascii_strcasecmp(type, formats[i])) {
                choice[0] = formats[i];
                break;
            }
    }
    gdk_clipboard_read_async(clipboard, choice[0] ? choice : types, G_PRIORITY_DEFAULT, cancel,
                             Reader::opened, new Reader(cancel, std::move(done)));
}
} // namespace temper
