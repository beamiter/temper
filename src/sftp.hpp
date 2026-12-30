#pragma once
#include <gtk/gtk.h>
#include <optional>
#include <string>
#include <vector>

namespace temper::sftp {
struct Entry {
    std::string name;
    GFileType type;
};
struct Result {
    std::vector<Entry> entries;
    std::string text, error;
    bool truncated = false;
    unsigned skipped = 0;
};
constexpr size_t max_text = 256 * 1024, max_rows = 4096;
constexpr size_t max_transfer = 16 * 1024 * 1024;
struct Transfer {
    size_t bytes = 0;
    std::string error;
};
bool valid_path(const std::string &path);
std::optional<std::string> root_uri(const std::string &address, const std::string &port);
// These synchronous GIO operations run off the UI thread.
Result read(GFile *file, bool preview, GCancellable *stop);
Transfer transfer(GFile *source, GFile *destination, GCancellable *stop);
void browse(GtkWindow *parent, const std::string &address, const std::string &port);
} // namespace temper::sftp
