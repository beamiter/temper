#include "excerpt.hpp"
#include "file_access.hpp"

#include <algorithm>
#include <cerrno>
#include <stdexcept>
#include <string_view>
#include <sys/stat.h>

namespace temper::excerpt {
namespace {
using namespace std;
constexpr size_t file_limit = 1024 * 1024, text_limit = 64 * 1024;
constexpr int lines_limit = 256;
constexpr auto changed = "The source changed while it was being read. Reload the file and try again.";

void check_path(const string &path) {
    if (path.size() > 4095 || !local::valid_path(path) || path.ends_with('/') ||
        path.find("//") != string::npos || path.find("/./") != string::npos || path.ends_with("/."))
        throw runtime_error("Choose an absolute local file path without unsafe characters.");
}

bool unchanged(int fd, const struct stat &before) {
    struct stat after{};
    return fd >= 0 && !fstat(fd, &after) && S_ISREG(after.st_mode) && before.st_dev == after.st_dev &&
           before.st_ino == after.st_ino && before.st_size == after.st_size &&
           before.st_mtim.tv_sec == after.st_mtim.tv_sec && before.st_mtim.tv_nsec == after.st_mtim.tv_nsec &&
           before.st_ctim.tv_sec == after.st_ctim.tv_sec && before.st_ctim.tv_nsec == after.st_ctim.tv_nsec;
}

void check_source(string_view source) {
    if (source.size() > file_limit)
        throw runtime_error("Source excerpts require files of 1 MiB or less.");
    if (!g_utf8_validate(source.data(), source.size(), nullptr))
        throw runtime_error("Source excerpts require UTF-8 text without NUL bytes.");
}

void normalize(string &source) {
    size_t dest = 0;
    for (size_t i = 0; i < source.size(); ++i) {
        if (source[i] == '\r' && i + 1 < source.size() && source[i + 1] == '\n') {
            // A snapshot may be passed through select() after read(). Never
            // turn a bare CR into a second line-ending normalization.
            if (dest && source[dest - 1] == '\r')
                throw runtime_error("Source excerpts require unambiguous line endings.");
            continue;
        }
        source[dest++] = source[i];
    }
    source.resize(dest);
}

void check_range(int first, int last, int limit) {
    if (first < 1 || last < first)
        throw runtime_error("Select a valid range of source lines.");
    if (last - first >= limit)
        throw runtime_error("The selected range has too many lines.");
}

void check_text(string_view text, int separators) {
    if (text.size() > text_limit)
        throw runtime_error("Select at most 64 KiB of source text.");
    if (!g_utf8_validate(text.data(), text.size(), nullptr))
        throw runtime_error("Source excerpts require UTF-8 text without NUL bytes.");
    // Preserve tabs and indentation, but never turn visible escape sequences
    // in the preview into control bytes in the clipboard.
    for (auto *p = text.data(); p < text.data() + text.size(); p = g_utf8_next_char(p)) {
        auto c = g_utf8_get_char(p);
        if (c == '\n')
            --separators;
        else if (c != '\t' && local::unsafe(c))
            throw runtime_error("The selected source contains unsafe control or formatting characters.");
    }
    if (separators)
        throw runtime_error("The excerpt does not match its source line range.");
}

string caption(const Segment &part) {
    string label;
    for (char c : local::fs::path(part.path).filename().string()) {
        // Escape Markdown syntax in the visible file name, including a
        // possible inline HTML tag, entity or image/link delimiter.
        if (string_view("\\[](){}*_`~<>!&|").find(c) != string_view::npos)
            label += '\\';
        label += c;
    }
    if (part.first) {
        label += ":" + to_string(part.first);
        if (part.last > part.first)
            label += "-" + to_string(part.last);
    }
    return label;
}

string language(const string &path) {
    auto name = local::fs::path(path);
    auto ext = local::fold(name.extension().string());
    if (name.filename() == "Makefile")
        return "makefile";
    if (name.filename() == "Dockerfile")
        return "dockerfile";
    if (name.filename() == "CMakeLists.txt")
        return "cmake";
    static constexpr pair<string_view, string_view> languages[] = {
        {".c", "c"},
        {".h", "c"},
        {".cpp", "cpp"},
        {".hpp", "cpp"},
        {".cc", "cpp"},
        {".cxx", "cpp"},
        {".hxx", "cpp"},
        {".rs", "rust"},
        {".go", "go"},
        {".cs", "csharp"},
        {".py", "python"},
        {".rb", "ruby"},
        {".php", "php"},
        {".lua", "lua"},
        {".swift", "swift"},
        {".java", "java"},
        {".kt", "kotlin"},
        {".scala", "scala"},
        {".sh", "bash"},
        {".bash", "bash"},
        {".zsh", "zsh"},
        {".fish", "fish"},
        {".ps1", "powershell"},
        {".vim", "vim"},
        {".js", "javascript"},
        {".mjs", "javascript"},
        {".cjs", "javascript"},
        {".jsx", "jsx"},
        {".ts", "typescript"},
        {".tsx", "tsx"},
        {".html", "html"},
        {".htm", "html"},
        {".css", "css"},
        {".xml", "xml"},
        {".svg", "xml"},
        {".json", "json"},
        {".yml", "yaml"},
        {".yaml", "yaml"},
        {".toml", "toml"},
        {".ini", "ini"},
        {".sql", "sql"},
        {".md", "markdown"},
        {".diff", "diff"},
        {".patch", "diff"},
        {".cmake", "cmake"},
    };
    for (auto [suffix, token] : languages)
        if (suffix == ext)
            return string(token);
    return {};
}

string fenced(const Segment &part, const string &heading) {
    check_text(part.text, part.last - part.first);
    size_t width = 3, run = 0;
    for (char c : part.text) {
        run = c == '`' ? run + 1 : 0;
        width = max(width, run + 1);
    }
    string fence(width, '`');
    return heading + "\n\n" + fence + language(part.path) + "\n" + part.text + "\n" + fence;
}
} // namespace

string read(const string &path, const local::ProjectRoot *project) {
    check_path(path);
    // Pin a regular inode before opening for read. O_PATH avoids opening
    // devices or blocking on a FIFO, even if the name is replaced mid-read.
    auto pin = [&] { return project ? project->pin(path) : local::lookup(path); };
    local::Fd pinned{pin()};
    struct stat st{};
    if (pinned.fd < 0 || fstat(pinned.fd, &st) || !S_ISREG(st.st_mode))
        throw runtime_error("Choose a readable regular file without symbolic links.");
    if (st.st_size < 0 || size_t(st.st_size) > file_limit)
        throw runtime_error("Source excerpts require files of 1 MiB or less.");
    local::Fd fd{open(("/proc/self/fd/" + to_string(pinned.fd)).c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK)};
    if (fd.fd < 0)
        throw runtime_error("Could not open the source file.");
    string bytes(size_t(st.st_size) + 1, '\0');
    size_t size = 0;
    while (size < bytes.size()) {
        auto n = ::read(fd.fd, bytes.data() + size, bytes.size() - size);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
            throw runtime_error("Could not read the source file.");
        if (!n)
            break;
        size += n;
    }
    if (size != size_t(st.st_size) || !unchanged(fd.fd, st))
        throw runtime_error(changed);
    bytes.resize(size);
    check_source(bytes);
    normalize(bytes);
    local::Fd current{pin()};
    if (!unchanged(current.fd, st))
        throw runtime_error(changed);
    return bytes;
}

Segment select(const string &path, const string &source, int first, int last) {
    check_path(path);
    check_range(first, last, lines_limit);
    check_source(source);
    string normalized;
    string_view input = source;
    if (input.find("\r\n") != string_view::npos) {
        normalized = source;
        normalize(normalized);
        input = normalized;
    }
    size_t begin = 0, start = 0;
    for (int line = 1; begin < input.size(); ++line) {
        if (line == first)
            start = begin;
        auto end = input.find('\n', begin);
        if (line == last) {
            auto text = input.substr(start, end == string_view::npos ? end : end - start);
            check_text(text, last - first);
            return {path, first, last, string(text)};
        }
        if (end == string_view::npos)
            break;
        begin = end + 1;
    }
    throw runtime_error("The selected lines are missing from the source file.");
}

string link(const Segment &part) {
    check_path(part.path);
    if (part.first || part.last)
        check_range(part.first, part.last, lines_limit);
    g_autofree char *encoded = g_uri_escape_string(part.path.c_str(), "/", true);
    string target(encoded);
    if (part.first) {
        target += "#L" + to_string(part.first);
        if (part.last > part.first)
            target += "-L" + to_string(part.last);
    }
    return "[" + caption(part) + "](" + target + ")";
}

string markdown(const Segment &part) {
    check_range(part.first, part.last, lines_limit);
    return fenced(part, link(part));
}

string anonymous(const Segment &part, int file_number) {
    check_path(part.path);
    // The grouped export can span several contiguous collected segments.
    check_range(part.first, part.last, 8 * lines_limit);
    if (file_number < 1)
        throw runtime_error("A positive file number is required.");
    return fenced(part, "File " + to_string(file_number) + " · " + caption(part));
}
} // namespace temper::excerpt
