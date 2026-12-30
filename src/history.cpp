#include "history.hpp"
#include "history_page.hpp"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <fcntl.h>
#include <filesystem>
#include <optional>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_set>
#include <utility>

namespace temper {
using std::int64_t;
using std::string;
using std::string_view;

bool is_interrupted(int code) {
    return code == 130 || code == 141 || code == 143 || (code >= 147 && code <= 150);
}

bool is_failure(int code) {
    return code > 0 && !is_interrupted(code);
}

bool safe_history_text(string_view text) {
    // Decode strictly. Invalid UTF-8, controls and invisible directional changes
    // must never reach an editable terminal line from a history file.
    if (text.empty() || text.size() > 256 * 1024)
        return false;
    while (!text.empty()) {
        unsigned c = static_cast<unsigned char>(text.front());
        text.remove_prefix(1);
        if (c < 32 || c == 127)
            return false;
        if (c < 128)
            continue;
        if (c < 0xc2 || c > 0xf4)
            return false;
        int n = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
        c &= 0x3f >> n;
        for (int i = 0; i < n; ++i) {
            if (text.empty() || (text.front() & 0xc0) != 0x80)
                return false;
            c = (c << 6) | (text.front() & 63);
            text.remove_prefix(1);
        }
        if (c < 160 || (n == 2 && c < 0x800) || (n == 3 && c < 0x10000) || (c >= 0xd800 && c <= 0xdfff) ||
            c > 0x10ffff || (c >= 0x200b && c <= 0x200f) || (c >= 0x2028 && c <= 0x202e) ||
            (c >= 0x2060 && c <= 0x206f) || c == 0x61c || c == 0xfeff || c == 0xfffd)
            return false;
    }
    return true;
}

namespace {
constexpr int64_t minute = 60'000, hour = minute * 60, day = hour * 24;

bool consume(string_view &text, string_view prefix) {
    if (!text.starts_with(prefix))
        return false;
    text.remove_prefix(prefix.size());
    return true;
}

void trim_left(string_view &text) {
    text.remove_prefix(std::min(text.size(), text.find_first_not_of(" \t")));
}

char ascii_lower(char c) {
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

bool fuzzy_match(string_view text, string_view query) {
    for (char c : query) {
        if (c == ' ' || c == '\t')
            continue;
        while (!text.empty() && ascii_lower(text.front()) != ascii_lower(c))
            text.remove_prefix(1);
        if (text.empty())
            return false;
        text.remove_prefix(1);
    }
    return true;
}

bool matches_age(string_view value, bool within, int64_t end_ms, int64_t now_ms) {
    if (end_ms <= 0 || now_ms < end_ms || value.empty())
        return false;
    int64_t count;
    auto [p, ec] = std::from_chars(value.data(), value.data() + value.size(), count);
    if (ec != std::errc{} || count <= 0)
        return false;
    auto unit = value.substr(p - value.data());
    int64_t scale = (unit == "m" || unit == "M" || unit == "分钟")   ? minute
                    : (unit == "h" || unit == "H" || unit == "小时") ? hour
                    : (unit == "d" || unit == "D" || unit == "天")   ? day
                                                                     : 0;
    if (!scale || count > ((1LL << 53) - 1) / scale)
        return false;
    return within == (now_ms - end_ms <= count * scale);
}

int take_code(string_view &value) {
    if (value.empty() || value.front() < '0' || value.front() > '9')
        return -1;
    int code;
    auto [p, ec] = std::from_chars(value.data(), value.data() + value.size(), code);
    if (ec != std::errc{} || p - value.data() > 3 || code > 255)
        return -1;
    value.remove_prefix(p - value.data());
    return code;
}

bool matches_codes(string_view value, int code) {
    bool found = false;
    size_t count = 0;
    for (char c : value)
        if ((c & 0xc0) != 0x80 && ++count > 64)
            return false;
    do {
        int lo = take_code(value);
        int hi = consume(value, "-") ? take_code(value) : lo;
        if (lo < 0 || hi < lo)
            return false;
        if (lo <= code && code <= hi)
            found = true;
    } while (consume(value, ",") || consume(value, "，") || consume(value, "、"));
    return found && value.empty();
}

string normalized_directory(string_view dir) {
    string path(dir);
    if (path.starts_with("\\\\") || (path.size() > 2 && path[1] == ':'))
        std::replace(path.begin(), path.end(), '\\', '/');
    while (path.size() > 1 && path.back() == '/')
        path.pop_back();
    return path;
}
} // namespace

string relative_age(int64_t end_ms, int64_t now_ms) {
    if (end_ms <= 0 || now_ms < end_ms)
        return {};
    auto age = now_ms - end_ms;
    if (age >= day)
        return std::to_string(age / day) + "d ago";
    if (age >= hour)
        return std::to_string(age / hour) + "h ago";
    if (age >= minute)
        return std::to_string(age / minute) + "m ago";
    return "just now";
}

bool match_history(const Block &b, string_view query, int64_t now_ms) {
    if (query.size() > 65530)
        return false;
    trim_left(query);
    consume(query, "@");
    trim_left(query);
    bool outcome = consume(query, "!");
    if (outcome && !is_failure(b.status))
        return false;
    bool directory = false;
    int literals = 0;
    for (;;) {
        trim_left(query);
        if (consume(query, "=")) {
            trim_left(query);
            return !query.empty() && b.command.find(query) != string::npos;
        }
        auto token = query.substr(0, query.find_first_of(" \t"));
        if (token == "--")
            return fuzzy_match(b.command, query.substr(2));
        auto split = std::min(token.find(':'), token.find("："));
        if (split == string_view::npos)
            break;
        auto key = token.substr(0, split);
        bool exclude = consume(key, "-");
        string name(key);
        std::transform(name.begin(), name.end(), name.begin(), ascii_lower);
        auto rest = query.substr(split + (token[split] == ':' ? 1 : 3));
        bool cmd = key == "cmd" || key == "命令";
        bool cwd = key == "cwd" || key == "目录";
        bool exact = key == "dir" || key == "精确目录";
        bool tree = key == "tree" || key == "目录树";
        bool within = name == "within" || key == "近";
        bool older = name == "older" || key == "早于";
        bool status = key == "status" || key == "状态";
        bool code = key == "exit" || key == "退出码";
        if (!(cmd || cwd || exact || tree || within || older || status || code))
            break;
        string_view value;
        if (rest.starts_with('"') || rest.starts_with("“")) {
            string_view close = consume(rest, "\"") ? "\"" : "”";
            if (close == "”")
                rest.remove_prefix(close.size());
            auto end = rest.find(close);
            if (end == string_view::npos || status || code || within || older)
                return false;
            value = rest.substr(0, end);
            rest.remove_prefix(end + close.size());
            if (!rest.empty() && rest.front() != ' ' && rest.front() != '\t')
                return false;
        } else {
            value = rest.substr(0, rest.find_first_of(" \t"));
            rest.remove_prefix(value.size());
        }
        if (value.find_first_not_of(" \t") == string_view::npos)
            return false;
        query = rest;
        if (within || older) {
            if (exclude || !matches_age(value, within, b.end_ms, now_ms))
                return false;
        } else if (status || code) {
            if (exclude || outcome)
                return false;
            outcome = true;
            if (code) {
                if (!matches_codes(value, b.status))
                    return false;
            } else if (value == "ok" || value == "success" || value == "成功") {
                if (b.status != 0)
                    return false;
            } else if (value == "failed" || value == "失败") {
                if (!is_failure(b.status))
                    return false;
            } else if (value == "interrupted" || value == "中断") {
                if (!is_interrupted(b.status))
                    return false;
            } else if (value == "unknown" || value == "未知") {
                if (b.status >= 0)
                    return false;
            } else
                return false;
        } else {
            if (++literals > 8)
                return false;
            if (!cmd && !exclude && std::exchange(directory, true))
                return false;
            bool match;
            if (cmd || cwd) {
                match = (cmd ? b.command : b.cwd).find(value) != string::npos;
            } else {
                auto path = normalized_directory(b.cwd), target = normalized_directory(value);
                match = path == target || (tree && path.starts_with(target == "/" ? "/" : target + "/"));
            }
            if (match == exclude)
                return false;
        }
    }
    return fuzzy_match(b.command, query);
}

namespace {
constexpr size_t max_file = 4 * 1024 * 1024, max_record = 1024 * 1024;

bool private_command(string_view command) {
    // Honour an explicit leading space and omit likely credentials entirely.
    // A placeholder in an editable command could itself have shell semantics.
    if (!safe_history_text(command) || command.starts_with(' '))
        return true;
    string lower(command);
    std::transform(lower.begin(), lower.end(), lower.begin(), ascii_lower);
    for (auto hint : {"password", "passwd", "secret", "token", "api_key", "api-key", "apikey",
                      "authorization:", "bearer ", "ghp_", "github_pat_", "private key", "sk-proj-",
                      "aws_access_key", "sshpass", "curl -u "})
        if (lower.find(hint) != string::npos)
            return true;
    auto scheme = lower.find("://");
    return scheme != string::npos && lower.find('@', scheme) != string::npos;
}

string quote_json(string_view text) {
    // All other characters requiring escapes have already been rejected.
    string result = "\"";
    for (char c : text) {
        if (c == '\\' || c == '"')
            result += '\\';
        result += c;
    }
    return result + '"';
}

string serialize(const Block &b) {
    auto cwd = b.cwd.size() <= 16384 && safe_history_text(b.cwd) ? quote_json(b.cwd) : "null";
    return "{\"command\":" + quote_json(b.command) + ",\"cwd\":" + cwd +
           ",\"exit_code\":" + std::to_string(b.status) +
           ",\"end_time_ms\":" + (b.end_ms > 0 ? std::to_string(b.end_ms) : "null") + "}\n";
}

// Parse only our compact, fixed schema. Reject unknown fields and escapes
// rather than partially recovering a command for insertion.
bool take_string(string_view &line, string &out) {
    if (!consume(line, "\""))
        return false;
    while (!line.empty()) {
        if (consume(line, "\""))
            return true;
        if (consume(line, "\\") && !line.starts_with('"') && !line.starts_with('\\'))
            return false;
        out += line.front();
        line.remove_prefix(1);
    }
    return false;
}

template <typename T> bool take_number(string_view &line, T &value) {
    if (consume(line, "null"))
        return true;
    if (line.empty())
        return false;
    auto [p, ec] = std::from_chars(line.data(), line.data() + line.size(), value);
    if (ec != std::errc{})
        return false;
    line.remove_prefix(p - line.data());
    return true;
}

std::optional<Block> deserialize(string_view line) {
    Block b;
    if (!consume(line, "{\"command\":") || !take_string(line, b.command) || !consume(line, ",\"cwd\":") ||
        !(consume(line, "null") || take_string(line, b.cwd)) || !consume(line, ",\"exit_code\":") ||
        !take_number(line, b.status) || !consume(line, ",\"end_time_ms\":") || !take_number(line, b.end_ms) ||
        line != "}" || private_command(b.command))
        return {};
    if (b.cwd.size() > 16384 || !safe_history_text(b.cwd))
        b.cwd.clear();
    return b;
}

struct File {
    int fd;
    explicit File(int value) : fd(value) {}
    ~File() {
        if (fd >= 0)
            ::close(fd);
    }
    File(const File &) = delete;
    File &operator=(const File &) = delete;
};

bool safe_inode(int fd, bool directory = false) {
    struct stat s{};
    if (fd < 0 || fstat(fd, &s) || s.st_uid != geteuid())
        return false;
    if (directory)
        return S_ISDIR(s.st_mode) && !(s.st_mode & 0022);
    return S_ISREG(s.st_mode) && s.st_nlink == 1 && !(s.st_mode & 0077);
}

bool write_all(int fd, string_view data) {
    while (!data.empty()) {
        auto n = ::write(fd, data.data(), data.size());
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return false;
        data.remove_prefix(n);
    }
    return true;
}

string read_tail(int fd, size_t limit) {
    auto size = lseek(fd, 0, SEEK_END);
    if (size <= 0)
        return {};
    auto start = std::max<off_t>(0, size - static_cast<off_t>(limit) - 1);
    string data(size - start, '\0');
    for (size_t pos = 0; pos < data.size();) {
        auto n = pread(fd, data.data() + pos, data.size() - pos, start + pos);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return {};
        pos += n;
    }
    if (data.size() > limit) {
        auto first = data.find('\n');
        if (first == string::npos)
            return {};
        data.erase(0, first + 1);
    }
    data.resize(data.rfind('\n') + 1);
    return data;
}

// Serialize writers on a stable lock inode, including across rotation.
void update(const string &path, string_view record) {
    if (path.empty())
        return;
    auto parent = std::filesystem::path(path).parent_path();
    if (parent.empty())
        parent = ".";
    std::error_code ec;
    if (std::filesystem::create_directories(parent, ec))
        chmod(parent.c_str(), 0700);
    if (ec)
        return;
    File dir(open(parent.c_str(), O_DIRECTORY | O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
    if (!safe_inode(dir.fd, true))
        return;
    constexpr int flags = O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
    File lock(open((path + ".lock").c_str(), flags | O_WRONLY | O_CREAT, 0600));
    if (!safe_inode(lock.fd))
        return;
    // Wait briefly for a concurrent append, but never hang the terminal on a
    // lock left in the hands of a stalled process.
    for (int attempt = 0; flock(lock.fd, LOCK_EX | LOCK_NB); ++attempt) {
        if (attempt == 25 || (errno != EWOULDBLOCK && errno != EINTR))
            return;
        usleep(1000);
    }
    File file(open(path.c_str(), flags | O_RDWR | O_CREAT | O_APPEND, 0600));
    if (!safe_inode(file.fd))
        return;
    if (record.empty()) {
        if (!ftruncate(file.fd, 0))
            fsync(file.fd);
        return;
    }
    auto size = lseek(file.fd, 0, SEEK_END);
    if (size < 0)
        return;
    char last;
    if (size && (pread(file.fd, &last, 1, size - 1) != 1 || last != '\n')) {
        // Discard a torn final record before appending.
        auto data = read_tail(file.fd, max_file / 2);
        if (size_t(size) <= max_file / 2 && ftruncate(file.fd, data.size()) == 0)
            size = data.size();
        else
            size = max_file;
    }
    if (size + record.size() <= max_file) {
        if (write_all(file.fd, record))
            fdatasync(file.fd);
        return;
    }
    auto data = read_tail(file.fd, max_file / 2);
    auto temp = path + ".XXXXXX";
    File next(mkostemp(temp.data(), O_CLOEXEC));
    if (next.fd < 0)
        return;
    if (write_all(next.fd, data) && write_all(next.fd, record) && !fsync(next.fd) &&
        !rename(temp.c_str(), path.c_str()))
        fsync(dir.fd);
    else
        unlink(temp.c_str());
}
} // namespace

HistoryPage::HistoryPage(const std::vector<Block> &pane) {
    std::unordered_set<string_view> seen;
    for (auto i = pane.rbegin(); i != pane.rend(); ++i) {
        if (i->private_record || private_command(i->command) || !seen.insert(i->command).second)
            continue;
        auto cwd = i->cwd.size() <= 16384 && safe_history_text(i->cwd) ? i->cwd : string{};
        records.push_back({i->command, {}, std::move(cwd), i->status, i->end_ms});
    }
}
void HistoryPage::append(std::vector<Block> persisted) {
    std::unordered_set<string_view> seen;
    for (auto &row : records)
        seen.insert(row.command);
    // History::load already returns one metadata record per distinct command.
    for (auto &row : persisted)
        if (!seen.contains(row.command))
            records.push_back(std::move(row));
}
std::vector<const Block *> HistoryPage::matches(string_view query, int64_t now) {
    std::vector<const Block *> result;
    next = 0;
    for (size_t index = starts.back(); index < records.size(); ++index) {
        if (!match_history(records[index], query, now))
            continue;
        if (result.size() == page_size) {
            next = index;
            break;
        }
        result.push_back(&records[index]);
    }
    return result;
}
bool HistoryPage::move(bool older) {
    if (older) {
        if (!next)
            return false;
        starts.push_back(next);
    } else {
        if (starts.size() == 1)
            return false;
        starts.pop_back();
    }
    next = 0;
    return true;
}

History::History(string path) : path_(std::move(path)) {
}

void History::append(const Block &b) {
    if (!path_.empty() && !b.private_record && !private_command(b.command))
        update(path_, serialize(b));
}

void History::clear() {
    update(path_, {});
}

std::vector<Block> History::load(size_t limit) const {
    if (path_.empty() || !limit)
        return {};
    File file(open(path_.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (!safe_inode(file.fd))
        return {};
    std::vector<Block> blocks;
    std::unordered_set<string> seen;
    auto data = read_tail(file.fd, max_file);
    string_view tail(data);
    while (!tail.empty() && blocks.size() < limit) {
        tail.remove_suffix(1);
        auto begin = tail.rfind('\n') + 1;
        auto line = tail.substr(begin);
        tail = tail.substr(0, begin);
        if (line.size() >= max_record)
            continue;
        auto b = deserialize(line);
        if (b && seen.insert(b->command).second)
            blocks.push_back(std::move(*b));
    }
    return blocks;
}
} // namespace temper
