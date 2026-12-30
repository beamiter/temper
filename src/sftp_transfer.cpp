#include "sftp.hpp"
#include <fcntl.h>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>

namespace temper::sftp {
namespace {
using namespace std;
constexpr auto nofollow = G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS;
constexpr auto type_attrs = "standard::type,standard::is-symlink";
constexpr auto source_attrs = "standard::type,standard::is-symlink,standard::size,etag::value";
} // namespace

bool check_remote_parents(GFile *file, const std::function<bool(GFile *)> &check) {
    using namespace std;
    if (!file || !check || !g_file_has_uri_scheme(file, "sftp"))
        return false;
    vector<unique_ptr<GFile, decltype(&g_object_unref)>> parents;
    auto *item = file;
    while (auto *parent = g_file_get_parent(item)) {
        parents.emplace_back(parent, g_object_unref);
        if (parents.size() > 64 || !g_file_has_uri_scheme(parent, "sftp"))
            return false;
        g_autofree char *name = g_file_get_basename(item);
        if (!name || strchr(name, '/') || !valid_path("/"s + name))
            return false;
        item = parent;
    }
    for (auto i = parents.rbegin(); i != parents.rend(); ++i)
        if (!check(i->get()))
            return false;
    return !parents.empty();
}

namespace {
struct Endpoint {
    int fd = -1;
    GFile *file = nullptr;
    ~Endpoint() {
        g_clear_object(&file);
        if (fd >= 0)
            close(fd);
    }
    bool prepare(GFile *selected, bool input, GCancellable *stop) {
        if (g_file_has_uri_scheme(selected, "sftp")) {
            file = G_FILE(g_object_ref(selected));
            // GIO/SFTP cannot pin a remote directory against concurrent server-side changes.
            return check_remote_parents(file, [stop](GFile *dir) {
                g_autoptr(GFileInfo) info = g_file_query_info(dir, type_attrs, nofollow, stop, nullptr);
                return info && !g_file_info_get_is_symlink(info) &&
                       g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY;
            });
        }
        if (!g_file_is_native(selected) || !g_file_has_uri_scheme(selected, "file"))
            return false;
        g_autofree char *name = g_file_get_path(selected);
        if (!name || !valid_path(name) || !strcmp(name, "/"))
            return false;
        // Pin the local source or destination directory before using GIO.
        // O_PATH lets us reject devices and FIFOs without opening them.
        constexpr int flags = O_PATH | O_NOFOLLOW | O_CLOEXEC;
        fd = open("/", flags | O_DIRECTORY);
        string path(name);
        size_t pos = 1;
        for (;;) {
            if (fd < 0 || g_cancellable_is_cancelled(stop))
                return false;
            auto slash = path.find('/', pos);
            if (slash == string::npos && !input)
                break;
            auto part = path.substr(pos, slash - pos);
            int next = openat(fd, part.c_str(), flags | (slash == string::npos ? 0 : O_DIRECTORY));
            close(fd);
            fd = next;
            if (slash == string::npos) {
                struct stat st{};
                if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode))
                    return false;
                break;
            }
            pos = slash + 1;
        }
        auto pinned = "/proc/self/fd/" + to_string(fd);
        if (!input)
            pinned += "/" + path.substr(pos);
        file = g_file_new_for_path(pinned.c_str());
        return true;
    }

    GFileInfo *inspect(GCancellable *stop) const {
        // The only local link followed is our own pinned descriptor.
        auto *info =
            g_file_query_info(file, source_attrs, fd < 0 ? nofollow : G_FILE_QUERY_INFO_NONE, stop, nullptr);
        if (info && ((fd < 0 && g_file_info_get_is_symlink(info)) ||
                     g_file_info_get_file_type(info) != G_FILE_TYPE_REGULAR ||
                     !g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_STANDARD_SIZE)))
            g_clear_object(&info);
        return info;
    }
};
} // namespace

Transfer transfer(GFile *source, GFile *destination, GCancellable *stop) {
    auto fail = [stop](string reason, bool uncertain = false) {
        if (g_cancellable_is_cancelled(stop))
            reason = "Transfer cancelled.";
        if (uncertain)
            reason += " Check the destination. A new file may be incomplete.";
        return Transfer{0, std::move(reason)};
    };
    if (g_cancellable_is_cancelled(stop))
        return fail({});
    Endpoint input, output;
    if (!input.prepare(source, true, stop))
        return fail("Cannot access the source. Use a regular file with no symbolic links.");
    g_autoptr(GFileInfo) before = input.inspect(stop);
    if (!before)
        return fail("A regular source file of known size is required.");
    auto size = g_file_info_get_size(before);
    if (size < 0 || size > goffset(max_transfer))
        return fail("Only files up to 16 MiB can be transferred.");
    auto check_destination = [&]() -> string {
        if (!output.prepare(destination, false, stop))
            return "Cannot access the destination folder. Check permissions and symbolic links.";
        g_autoptr(GError) error = nullptr;
        g_autoptr(GFileInfo) existing = g_file_query_info(output.file, type_attrs, nofollow, stop, &error);
        if (existing)
            return "Destination already exists. Choose a different folder or filename.";
        if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND))
            return "Cannot verify that the destination is unused.";
        return {};
    };
    // Check and pin the local download folder before transferring the payload.
    // For SFTP uploads, check remote parents immediately before creation.
    if (g_file_is_native(destination))
        if (auto message = check_destination(); !message.empty())
            return fail(message);
    // No destination exists on our behalf until a complete, bounded read.
    g_autoptr(GFileInputStream) in = g_file_read(input.file, stop, nullptr);
    if (!in)
        return fail("Could not open the source file.");
    vector<char> bytes(size + 1);
    gsize count = 0;
    if (!g_input_stream_read_all(G_INPUT_STREAM(in), bytes.data(), bytes.size(), &count, stop, nullptr) ||
        !g_input_stream_close(G_INPUT_STREAM(in), stop, nullptr))
        return fail("Could not read the complete source file.");
    g_autoptr(GFileInfo) after = input.inspect(stop);
    if (count != gsize(size) || !after || g_file_info_get_size(after) != size ||
        g_strcmp0(g_file_info_get_etag(before), g_file_info_get_etag(after)))
        return fail("Source file changed during transfer. Select it again.");
    if (!output.file)
        if (auto message = check_destination(); !message.empty())
            return fail(message);
    g_autoptr(GError) error = nullptr;
    // The query is a courtesy. Exclusive creation enforces no replacement
    // even if the name appeared after that check. Never unlink by path.
    g_autoptr(GFileOutputStream) out = g_file_create(output.file, G_FILE_CREATE_PRIVATE, stop, &error);
    if (!out) {
        if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_EXISTS))
            return fail("Destination already exists. Nothing overwritten.");
        return fail("Could not create the destination file.", true);
    }
    auto *stream = G_OUTPUT_STREAM(out);
    bool written = g_output_stream_write_all(stream, bytes.data(), count, nullptr, stop, nullptr);
    if (!g_output_stream_close(stream, stop, nullptr) || !written)
        return fail("Could not finish writing the file.", true);
    return {count, {}};
}
} // namespace temper::sftp
