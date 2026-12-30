#include "media_clip.hpp"
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>

namespace temper {
using namespace std;

// Feed the demuxer a seekable anonymous descriptor, never a name or URL
// derived from terminal output. Only one frame at a time is read ahead.
shared_ptr<MediaClip> MediaClip::open(const MediaEvent &event) {
    if ((event.format != "mp4" && event.format != "webm") || event.bytes.empty() ||
        event.bytes.size() > 4 * 1024 * 1024)
        return {};
    int fd = memfd_create("temper-clip", MFD_CLOEXEC);
    if (fd < 0)
        return {};
    if (write(fd, event.bytes.data(), event.bytes.size()) != ssize_t(event.bytes.size()) ||
        lseek(fd, 0, SEEK_SET) != 0) {
        close(fd);
        return {};
    }
    auto flags = GSubprocessFlags(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE);
    g_autoptr(GSubprocessLauncher) launcher = g_subprocess_launcher_new(flags);
    g_subprocess_launcher_take_stdin_fd(launcher, fd);
    char *empty[] = {nullptr};
    g_subprocess_launcher_set_environ(launcher, empty);
    g_subprocess_launcher_set_child_setup(
        launcher,
        [](gpointer) {
            constexpr rlimit memory{1024ul * 1024 * 1024, 1024ul * 1024 * 1024}, time{90, 92};
            setrlimit(RLIMIT_AS, &memory);
            setrlimit(RLIMIT_CPU, &time);
        },
        nullptr, nullptr);
    auto *child = g_subprocess_launcher_spawn(
        launcher, nullptr, "/usr/bin/ffmpeg", "-nostdin", "-v", "error", "-cpucount", "1", "-threads", "1",
        "-filter_threads", "1", "-max_pixels", "8294400", "-protocol_whitelist", "fd", "-f",
        event.format == "mp4" ? "mov" : "matroska", "-i", "fd:", "-map", "0:v:0", "-t", "120", "-an", "-sn",
        "-dn", "-vf",
        "fps=15,scale=640:360:force_original_aspect_ratio=decrease,pad=640:360:(ow-iw)/2:(oh-ih)/2",
        "-threads", "1", "-pix_fmt", "rgb24", "-f", "rawvideo", "pipe:1", nullptr);
    if (!child)
        return {};
    auto clip = make_shared<MediaClip>();
    clip->child = child;
    clip->read_frame();
    return clip;
}
void MediaClip::stop() {
    if (timer) {
        g_source_remove(timer);
        timer = 0;
    }
    if (!child)
        return;
    g_cancellable_cancel(cancel);
    g_subprocess_force_exit(child);
    g_clear_object(&child);
}
MediaClip::~MediaClip() {
    stop();
    g_object_unref(cancel);
}
void MediaClip::read_frame() {
    struct Request {
        weak_ptr<MediaClip> owner;
        shared_ptr<GdkPixbuf> next;
    };
    auto *pixels = gdk_pixbuf_new(GDK_COLORSPACE_RGB, false, 8, width, height);
    if (!pixels)
        return stop();
    auto *request = new Request{weak_from_this(), shared_ptr<GdkPixbuf>(pixels, g_object_unref)};
    g_input_stream_read_all_async(
        g_subprocess_get_stdout_pipe(child), gdk_pixbuf_get_pixels(pixels),
        gdk_pixbuf_get_byte_length(pixels), G_PRIORITY_DEFAULT, cancel,
        [](GObject *source, GAsyncResult *res, gpointer data) {
            unique_ptr<Request> req(static_cast<Request *>(data));
            auto self = req->owner.lock();
            gsize received = 0;
            bool ok = g_input_stream_read_all_finish(G_INPUT_STREAM(source), res, &received, nullptr);
            if (!self)
                return;
            if (!ok || received != gdk_pixbuf_get_byte_length(req->next.get()))
                return self->stop();
            self->current = std::move(req->next);
            self->timer = g_timeout_add(
                66,
                [](gpointer p) -> gboolean {
                    auto *clip = static_cast<MediaClip *>(p);
                    clip->timer = 0;
                    clip->read_frame();
                    return G_SOURCE_REMOVE;
                },
                self.get());
        },
        request);
}
} // namespace temper
