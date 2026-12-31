#include "preview_document.hpp"
#include <cerrno>
#include <charconv>
#include <csignal>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <poll.h>
#include <stdexcept>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

namespace temper::local::document {
namespace {
using namespace std;
constexpr unsigned edge = 1600, max_pages = 10000;
constexpr auto invalid = "Cannot preview this PDF. It may be damaged, encrypted or over the preview limits.";

void restrict_child(gpointer) {
    constexpr rlimit memory{512 * 1024 * 1024, 512 * 1024 * 1024}, cpu{5, 5}, none{};
    if (setpgid(0, 0) || prctl(PR_SET_PDEATHSIG, SIGKILL) || setrlimit(RLIMIT_AS, &memory) ||
        setrlimit(RLIMIT_CPU, &cpu) || setrlimit(RLIMIT_FSIZE, &none) || setrlimit(RLIMIT_CORE, &none))
        _exit(126);
}

struct Child {
    GPid pid{};
    ~Child() {
        if (pid > 0) {
            kill(-pid, SIGKILL);
            while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {
            }
            g_spawn_close_pid(pid);
        }
    }
};

// The two helpers read the same sealed snapshot. No path or document metadata
// reaches the command line, and no temporary file is placed in the project.
string run(int input, const char *const *args, size_t limit) {
    if (lseek(input, 0, SEEK_SET) != 0)
        throw runtime_error("Cannot prepare the PDF snapshot.");
    const char *env[] = {"PATH=/usr/bin:/bin", "LC_ALL=C", "HOME=/nonexistent", nullptr};
    auto flags = GSpawnFlags(G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_CLOEXEC_PIPES | G_SPAWN_STDERR_TO_DEV_NULL);
    Child child;
    g_autofd int out = -1;
    if (!g_spawn_async_with_pipes_and_fds("/", args, env, flags, restrict_child, nullptr, input, -1, -1,
                                          nullptr, nullptr, 0, &child.pid, nullptr, &out, nullptr, nullptr))
        throw runtime_error("Cannot start PDF preview. Install poppler-utils and try again.");

    auto deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
    string data(limit + 1, '\0');
    size_t used = 0;
    bool eof = false;
    for (;;) {
        auto remaining = deadline - g_get_monotonic_time();
        if (remaining <= 0)
            throw runtime_error("PDF preview timed out.");
        if (!eof) {
            pollfd stream{out, POLLIN, 0};
            int ready = poll(&stream, 1, int(remaining / 1000 + 1));
            if (ready < 0 && errno == EINTR)
                continue;
            if (ready < 0)
                throw runtime_error(invalid);
            if (!ready)
                continue;
            auto n = read(out, data.data() + used, data.size() - used);
            if (n < 0 && errno == EINTR)
                continue;
            if (n < 0 || used + size_t(n) > limit)
                throw runtime_error(invalid);
            used += size_t(n);
            eof = n == 0;
            continue;
        }
        // EOF can precede exit. Keep the same deadline through shutdown.
        int status{};
        auto pid = waitpid(child.pid, &status, WNOHANG);
        if (pid < 0 && errno == EINTR)
            continue;
        if (!pid) {
            g_usleep(2000);
            continue;
        }
        g_spawn_close_pid(child.pid);
        child.pid = 0;
        if (pid < 0 || !WIFEXITED(status) || WEXITSTATUS(status))
            throw runtime_error(invalid);
        data.resize(used);
        return data;
    }
}

unsigned decimal(string_view token, unsigned maximum) {
    unsigned n{};
    auto [end, ec] = from_chars(token.begin(), token.end(), n);
    if (ec != errc{} || end != token.end() || !n || n > maximum)
        throw runtime_error(invalid);
    return n;
}

unsigned page_count(string_view info) {
    unsigned pages = 0;
    while (!info.empty()) {
        auto end = info.find('\n');
        auto line = info.substr(0, end);
        if (line.starts_with("Pages:")) {
            // Metadata can contain newlines. Reject ambiguous counts.
            if (pages)
                throw runtime_error(invalid);
            line.remove_prefix(6);
            while (line.starts_with(' '))
                line.remove_prefix(1);
            pages = decimal(line, max_pages);
        }
        if (end == string_view::npos)
            break;
        info.remove_prefix(end + 1);
    }
    if (!pages)
        throw runtime_error(invalid);
    return pages;
}

shared_ptr<GdkPixbuf> raster(string_view ppm) {
    // pdftoppm emits the binary P6 format. Consume exactly the header so
    // whitespace-valued bytes at the start of the first pixel are preserved.
    if (!ppm.starts_with("P6\n"))
        throw runtime_error(invalid);
    ppm.remove_prefix(3);
    auto space = ppm.find(' '), end = ppm.find('\n');
    if (space >= end || end == string_view::npos || !ppm.substr(end).starts_with("\n255\n"))
        throw runtime_error(invalid);
    auto w = decimal(ppm.substr(0, space), edge);
    auto h = decimal(ppm.substr(space + 1, end - space - 1), edge);
    ppm.remove_prefix(end + 5);
    if (ppm.size() != w * h * 3)
        throw runtime_error(invalid);
    g_autoptr(GBytes) pixels = g_bytes_new(ppm.data(), ppm.size());
    return {gdk_pixbuf_new_from_bytes(pixels, GDK_COLORSPACE_RGB, false, 8, w, h, w * 3), g_object_unref};
}
} // namespace

Page pdf(std::string_view bytes, unsigned page) {
    if (bytes.size() > 64 * 1024 * 1024)
        throw std::runtime_error("PDF preview limit is 64 MiB.");
    if (bytes.substr(0, 1024).find("%PDF-") == std::string_view::npos)
        throw std::runtime_error(invalid);
    g_autofd int fd = memfd_create("temper-pdf", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0 || write(fd, bytes.data(), bytes.size()) != ssize_t(bytes.size()) ||
        fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL))
        throw std::runtime_error("Cannot prepare the PDF snapshot.");
    const char *info[] = {"/usr/bin/pdfinfo", "-", nullptr};
    Page result;
    result.label = "PDF";
    result.pages = page_count(run(fd, info, 256 * 1024));
    result.number = page && page <= result.pages ? page : 1;
    auto n = std::to_string(result.number);
    const char *render[] = {"/usr/bin/pdftoppm", "-scale-to", "1600",    "-singlefile", "-f",
                            n.c_str(),           "-l",        n.c_str(), "-",           nullptr};
    result.image = raster(run(fd, render, edge * edge * 3 + 64));
    return result;
}
} // namespace temper::local::document
