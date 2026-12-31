#include "file_ops.hpp"
#include <array>
#include <cerrno>
#include <cstdio>
#include <dirent.h>
#include <fcntl.h>
#include <gio/gio.h>
#include <limits.h>
#include <memory>
#include <set>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace temper::file_ops {
namespace {
using namespace std;
using Stat = struct stat;
constexpr int directory = O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
struct Error {
    const char *message;
    bool conflict = false;
};
[[noreturn]] void fail(const char *message) {
    switch (errno) {
    case EEXIST:
    case ENOTEMPTY:
        throw Error{"An item with this name already exists."};
    case EACCES:
    case EPERM:
        throw Error{"Permission denied."};
    case ENOSPC:
    case EDQUOT:
        throw Error{"Insufficient space at the destination."};
    case EXDEV:
        throw Error{"Moving between filesystems is not supported. Use Copy instead."};
    default:
        throw Error{message};
    }
}
struct Fd {
    int fd;
    explicit Fd(int value) : fd(value) {
        if (fd < 0)
            fail("Cannot open this item. Check the path and avoid symbolic links.");
    }
    Fd(const Fd &) = delete;
    ~Fd() {
        if (fd >= 0)
            close(fd);
    }
    Stat info() const {
        Stat st{};
        if (fstat(fd, &st))
            fail("Cannot inspect the item.");
        return st;
    }
};
bool same(const Stat &a, const Stat &b) {
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}
void verify(const Stat &st, uint64_t device, uint64_t inode) {
    if (inode && (st.st_dev != device || st.st_ino != inode))
        throw Error{"This item or its directory changed. Refresh and select it again."};
}
void validate(string_view part) {
    if (part.empty() || part == "." || part == ".." || part.size() > NAME_MAX ||
        part.find('/') != string_view::npos || !g_utf8_validate(part.data(), part.size(), nullptr))
        throw Error{"Choose a single valid UTF-8 name other than . or .."};
    for (auto p = part.data(); p < part.data() + part.size(); p = g_utf8_next_char(p)) {
        auto c = g_utf8_get_char(p);
        if (g_unichar_iscntrl(c) || c == 0x2028 || c == 0x2029 || g_unichar_type(c) == G_UNICODE_FORMAT)
            throw Error{"Names cannot contain control or formatting characters."};
    }
}

// Walk one component at a time, retaining the final directory descriptor for mutations.
struct Path {
    Fd parent{open("/", directory)};
    string name;
    explicit Path(string_view path, const Stat *exclude = nullptr) {
        if (path.size() < 2 || path.size() >= PATH_MAX || !path.starts_with('/'))
            throw Error{"Choose an absolute path other than the filesystem root."};
        path.remove_prefix(1);
        for (;;) {
            auto slash = path.find('/');
            auto part = path.substr(0, slash);
            validate(part);
            name = part;
            if (slash == path.npos)
                return;
            Fd next(openat(parent.fd, name.c_str(), directory));
            if (exclude && same(next.info(), *exclude))
                throw Error{"The destination cannot be inside the source folder."};
            swap(parent.fd, next.fd);
            path.remove_prefix(slash + 1);
        }
    }
    void require_missing() const {
        Stat st{};
        if (!fstatat(parent.fd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW))
            throw Error{"An item with this name already exists.", true};
        if (errno != ENOENT)
            fail("Cannot inspect the destination.");
    }
    void check_name(const Stat &expected) const {
        Stat now{};
        if (fstatat(parent.fd, name.c_str(), &now, AT_SYMLINK_NOFOLLOW) || !same(expected, now))
            throw Error{"This item changed. Refresh and select it again."};
    }
};
void move_item(int from, const string &name, const Path &dest) {
    if (renameat2(from, name.c_str(), dest.parent.fd, dest.name.c_str(), RENAME_NOREPLACE)) {
        if (errno == EEXIST || errno == ENOTEMPTY)
            throw Error{"An item with this name already exists.", true};
        fail("Cannot move the item without replacing an existing entry.");
    }
}
void make_folder(int parent, const string &name) {
    if (mkdirat(parent, name.c_str(), 0700))
        fail("Cannot create the folder.");
}
Fd new_file(int parent, const string &name) {
    return Fd(openat(parent, name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
}

// Roll back only our own entries. Never walk an untrusted replacement or remove
// unrelated objects that may have appeared in a staging directory.
struct Created {
    string name;
    Stat id{};
    vector<Created> children;
    explicit Created(string filename) : name(std::move(filename)) {}
    bool matches(int parent) const {
        Stat st{};
        return id.st_ino && !fstatat(parent, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) && same(st, id);
    }
    void rollback(int parent) const noexcept {
        if (!matches(parent))
            return;
        if (S_ISDIR(id.st_mode)) {
            int fd = openat(parent, name.c_str(), directory);
            Stat st{};
            if (fd < 0)
                return;
            if (!fstat(fd, &st) && same(st, id))
                for (auto &child : children)
                    child.rollback(fd);
            close(fd);
        }
        if (matches(parent))
            unlinkat(parent, name.c_str(), S_ISDIR(id.st_mode) ? AT_REMOVEDIR : 0);
    }
};

struct Copy {
    size_t entries = 0;
    off_t remaining = 256 << 20;
    set<pair<dev_t, ino_t>> visited;

    void file(const Fd &source, const Stat &st, int parent, Created &target) {
        if (st.st_size < 0 || st.st_size > remaining)
            throw Error{"Copies are limited to 256 MiB."};
        remaining -= st.st_size;
        // Reopen the checked regular inode rather than a path that could now name a device.
        Fd in(open(("/proc/self/fd/" + to_string(source.fd)).c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK));
        auto out = new_file(parent, target.name);
        target.id = out.info();
        array<char, 65536> buffer;
        off_t copied = 0;
        for (;;) {
            auto n = read(in.fd, buffer.data(), buffer.size());
            if (n < 0 && errno == EINTR)
                continue;
            if (n < 0)
                fail("Cannot read the source file.");
            if (!n)
                break;
            copied += n;
            if (copied > st.st_size)
                throw Error{"The source changed during copying."};
            for (ssize_t offset = 0; offset < n;) {
                auto written = write(out.fd, buffer.data() + offset, n - offset);
                if (written < 0 && errno == EINTR)
                    continue;
                if (written <= 0)
                    fail("Cannot write the copy.");
                offset += written;
            }
        }
        if (copied != st.st_size)
            throw Error{"The source changed during copying."};
        if (((st.st_mode & S_IXUSR) && fchmod(out.fd, 0700)) || close(exchange(out.fd, -1)))
            fail("Cannot finish writing the copy.");
    }

    void tree(const Fd &source, int parent, Created &target, size_t depth = 0) {
        if (++entries > 4096 || depth > 16)
            throw Error{"Copies are limited to 4096 items and 16 nested levels."};
        auto st = source.info();
        if (S_ISREG(st.st_mode)) {
            file(source, st, parent, target);
        } else if (S_ISDIR(st.st_mode)) {
            if (!visited.emplace(st.st_dev, st.st_ino).second)
                throw Error{"Cannot copy a folder into itself or follow a directory cycle."};
            Fd read_dir(openat(source.fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
            unique_ptr<DIR, void (*)(DIR *)> stream(fdopendir(read_dir.fd), [](DIR *p) { closedir(p); });
            if (!stream)
                fail("Cannot open the source folder.");
            read_dir.fd = -1;
            make_folder(parent, target.name);
            Fd dest(openat(parent, target.name.c_str(), directory));
            target.id = dest.info();
            visited.emplace(target.id.st_dev, target.id.st_ino);
            for (;;) {
                errno = 0;
                auto *entry = readdir(stream.get());
                if (!entry) {
                    if (errno)
                        fail("Cannot read the source folder.");
                    break;
                }
                string_view name(entry->d_name);
                if (name == "." || name == "..")
                    continue;
                validate(name);
                Fd child(openat(source.fd, entry->d_name, O_PATH | O_NOFOLLOW | O_CLOEXEC));
                if (child.info().st_dev != st.st_dev)
                    throw Error{"Cannot copy across nested filesystems."};
                tree(child, dest.fd, target.children.emplace_back(entry->d_name), depth + 1);
            }
        } else
            throw Error{"Copies cannot contain symbolic links or special files."};
        auto now = source.info();
        if (st.st_ctim.tv_sec != now.st_ctim.tv_sec || st.st_ctim.tv_nsec != now.st_ctim.tv_nsec)
            throw Error{"The source changed during copying."};
    }
};

void execute(const Request &request) {
    auto action = request.action;
    if (action == Action::NewFile || action == Action::NewFolder) {
        if (!request.source.empty() || request.inode)
            throw Error{"Creating an item requires only a destination."};
        Path dest(request.destination);
        verify(dest.parent.info(), request.parent_device, request.parent_inode);
        if (action == Action::NewFile)
            new_file(dest.parent.fd, dest.name);
        else
            make_folder(dest.parent.fd, dest.name);
        return;
    }
    Path source(request.source);
    Fd ref(openat(source.parent.fd, source.name.c_str(), O_PATH | O_NOFOLLOW | O_CLOEXEC));
    auto st = ref.info();
    verify(st, request.device, request.inode);
    if (!S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode))
        throw Error{"Choose a regular file or folder without symbolic links."};
    if (action == Action::Trash) {
        if (!request.destination.empty())
            throw Error{"Moving to Trash requires only a source."};
        verify(source.parent.info(), request.parent_device, request.parent_inode);
        g_autoptr(GFile) item = g_file_new_for_path(request.source.c_str());
        // GIO takes a pathname. Recheck the full path immediately before giving it to GIO.
        Path live(request.source);
        if (!same(source.parent.info(), live.parent.info()))
            throw Error{"The containing folder changed. Refresh and select the item again."};
        live.check_name(st);
        if (!g_file_trash(item, nullptr, nullptr))
            throw Error{"Cannot move this item to Trash. No permanent deletion was attempted."};
        return;
    }
    Path dest(request.destination, S_ISDIR(st.st_mode) ? &st : nullptr);
    auto parent = dest.parent.info();
    verify(parent, request.parent_device, request.parent_inode);
    dest.require_missing();
    if (action == Action::Copy) {
        g_autofree char *uuid = g_uuid_string_random();
        Created temp(string(".temper-copy-") + uuid);
        try {
            Copy{}.tree(ref, dest.parent.fd, temp);
            Path(request.source).check_name(st);
            if (!same(parent, Path(request.destination).parent.info()) || !temp.matches(dest.parent.fd))
                throw Error{"The destination changed during copying."};
            move_item(dest.parent.fd, temp.name, dest);
        } catch (...) {
            temp.rollback(dest.parent.fd);
            throw;
        }
        return;
    }
    if (action != Action::Rename && action != Action::Move)
        throw Error{"Unknown file action."};
    if (action == Action::Rename && !same(source.parent.info(), parent))
        throw Error{"Rename requires a name in the same folder."};
    source.check_name(st);
    move_item(source.parent.fd, source.name, dest);
}
} // namespace

string run(const Request &request) noexcept {
    try {
        execute(request);
        return {};
    } catch (const Error &error) {
        return error.message;
    } catch (...) {
        return "File operation failed.";
    }
}

BatchResult run_batch(const vector<Request> &jobs) {
    BatchResult result;
    result.completed.reserve(jobs.size());
    for (const auto &job : jobs) {
        try {
            execute(job);
        } catch (const Error &e) {
            if (e.conflict && jobs.size() > 1 && (job.action == Action::Copy || job.action == Action::Move)) {
                result.conflicts.push_back(job.destination);
                continue;
            }
            result.error = e.message;
            break;
        } catch (...) {
            result.error = "File operation failed.";
            break;
        }
        result.completed.push_back(job);
    }
    auto done = result.completed.size();
    if (result.conflicts.empty() && result.error.empty())
        result.summary = done == 1 ? "Done" : to_string(done) + " items completed";
    else if (jobs.size() == 1)
        result.summary = result.error;
    else {
        result.summary = to_string(done) + "/" + to_string(jobs.size()) + " completed.";
        if (!result.conflicts.empty())
            result.summary += " Skipped " + to_string(result.conflicts.size()) + " existing " +
                              (result.conflicts.size() == 1 ? "item." : "items.");
        if (!result.error.empty())
            result.summary += " " + result.error;
    }
    return result;
}
} // namespace temper::file_ops
