#pragma once
#include <fcntl.h>
#include <filesystem>
#include <functional>
#include <gtk/gtk.h>
#include <memory>
#include <string>
#include <sys/stat.h>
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
inline int descend(Fd &dir, const fs::path &relative) {
    for (const auto &part : relative) {
        int next = openat(dir.fd, part.c_str(), O_PATH | O_NOFOLLOW | O_CLOEXEC);
        if (next < 0)
            return -1;
        close(dir.fd);
        dir.fd = next;
    }
    return std::exchange(dir.fd, -1);
}
inline int lookup(const string &path) {
    Fd dir{open("/", O_PATH | O_DIRECTORY | O_CLOEXEC)};
    return descend(dir, fs::path(path).relative_path());
}

// Keep the original directory alive even if its name is reused. Revalidating
// the name alone is insufficient: all file lookups must start at the held fd.
class ProjectRoot {
    string path;
    Fd directory;

    ProjectRoot(string name, Fd &dir) : path(std::move(name)), directory{std::exchange(dir.fd, -1)} {}
    static bool safe(const string &name) {
        if (name.size() > 4095 || !valid_path(name))
            return false;
        for (const auto &part : fs::path(name))
            if (!g_ascii_strcasecmp(part.c_str(), ".git"))
                return false;
        return true;
    }

  public:
    ProjectRoot(const ProjectRoot &) = delete;
    ProjectRoot &operator=(const ProjectRoot &) = delete;
    static std::shared_ptr<const ProjectRoot> open(const string &absolute_dir) {
        if (!safe(absolute_dir))
            return {};
        auto name = fs::path(absolute_dir).lexically_normal();
        if (!name.has_filename())
            name = name.parent_path();
        if (name == name.root_path())
            return {};
        Fd dir{lookup(name)};
        struct stat st{};
        if (dir.fd < 0 || fstat(dir.fd, &st) || !S_ISDIR(st.st_mode))
            return {};
        return std::shared_ptr<const ProjectRoot>(new ProjectRoot(name, dir));
    }
    bool current() const {
        Fd now{lookup(path)};
        struct stat original{}, found{};
        return now.fd >= 0 && !fstat(directory.fd, &original) && !fstat(now.fd, &found) &&
               original.st_dev == found.st_dev && original.st_ino == found.st_ino;
    }
    bool contains(const string &file) const {
        return file.starts_with(path + "/") && safe(file) && !file.ends_with('/') &&
               fs::path(file).lexically_normal().native() == file;
    }
    int pin(const string &file) const {
        if (!contains(file) || !current())
            return -1;
        Fd dir{fcntl(directory.fd, F_DUPFD_CLOEXEC, 0)};
        return descend(dir, file.substr(path.size() + 1));
    }
};

void preview_selected_file(GtkWindow *parent, const string &path);
} // namespace temper::local
