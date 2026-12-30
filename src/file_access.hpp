#pragma once
#include <fcntl.h>
#include <filesystem>
#include <functional>
#include <gtk/gtk.h>
#include <memory>
#include <string>
#include <unistd.h>
#include <utility>

namespace temper::local {
namespace fs = std::filesystem;
using std::string;

inline string fold(const string &s) {
    auto *data = g_utf8_casefold(s.c_str(), -1);
    string result(data);
    g_free(data);
    return result;
}
inline bool unsafe(gunichar c) {
    return g_unichar_iscntrl(c) || c == 0x2028 || c == 0x2029 || g_unichar_type(c) == G_UNICODE_FORMAT;
}
inline bool valid_path(const string &path) {
    if (!path.starts_with('/') || !g_utf8_validate(path.data(), path.size(), nullptr))
        return false;
    for (auto p = path.c_str(); *p; p = g_utf8_next_char(p))
        if (unsafe(g_utf8_get_char(p)))
            return false;
    for (const auto &part : fs::path(path))
        if (part == "..")
            return false;
    return true;
}

// Work on immutable input off the GTK thread. Only deliver to a live view.
template <class T>
void background(GtkWidget *owner, std::function<T()> work, std::function<void(T)> deliver) {
    struct Job {
        GWeakRef owner;
        std::function<T()> work;
        std::function<void(T)> deliver;
        ~Job() { g_weak_ref_clear(&owner); }
    };
    auto *job = new Job{{}, std::move(work), std::move(deliver)};
    g_weak_ref_init(&job->owner, owner);
    auto *task = g_task_new(
        nullptr, nullptr,
        [](GObject *, GAsyncResult *res, gpointer) {
            auto *j = static_cast<Job *>(g_task_get_task_data(G_TASK(res)));
            std::unique_ptr<T> value(static_cast<T *>(g_task_propagate_pointer(G_TASK(res), nullptr)));
            if (auto *widget = g_weak_ref_get(&j->owner)) {
                if (gtk_widget_get_first_child(GTK_WIDGET(widget)))
                    j->deliver(std::move(*value));
                g_object_unref(widget);
            }
        },
        nullptr);
    g_task_set_task_data(task, job, [](gpointer p) { delete static_cast<Job *>(p); });
    g_task_run_in_thread(task, [](GTask *t, gpointer, gpointer p, GCancellable *) {
        auto *j = static_cast<Job *>(p);
        g_task_return_pointer(t, new T(j->work()), [](gpointer q) { delete static_cast<T *>(q); });
    });
    g_object_unref(task);
}

struct Fd {
    int fd;
    ~Fd() {
        if (fd >= 0)
            close(fd);
    }
};
// O_PATH does not open a device or wait for a writer on a FIFO. Follow no
// symlinks, even in parent directories, and keep the same inode for the read.
inline int lookup(const string &path) {
    Fd dir{open("/", O_PATH | O_DIRECTORY | O_CLOEXEC)};
    for (const auto &part : fs::path(path).relative_path()) {
        int next = openat(dir.fd, part.c_str(), O_PATH | O_NOFOLLOW | O_CLOEXEC);
        if (next < 0)
            return -1;
        close(dir.fd);
        dir.fd = next;
    }
    return std::exchange(dir.fd, -1);
}

void preview_selected_file(GtkWindow *parent, const string &path);
} // namespace temper::local
