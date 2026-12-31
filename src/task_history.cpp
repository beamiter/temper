#include "task_history.hpp"
#include "file_access.hpp"
#include <algorithm>
#include <cerrno>
#include <charconv>
#include <iterator>
#include <set>
#include <stdexcept>
#include <sys/file.h>
#include <sys/stat.h>

namespace temper::task_history {
namespace {
using namespace std;
using local::Fd;
namespace fs = std::filesystem;
using Phase = TaskPhase;
using Check = TaskCheck;
constexpr size_t limit = 128, max_bytes = 2 * 1024 * 1024;
constexpr int64_t last_timestamp = 253402300799999999LL; // End of year 9999 in UTC microseconds.
constexpr auto invalid = "Invalid task result or history format.";
constexpr auto unsafe = "Task history requires private local storage without links.";
constexpr auto stale = "The task result or directory changed. Reopen history and try again.";
constexpr auto failed = "Cannot save task history.";
void require(bool ok, const char *message = invalid) {
    if (!ok)
        throw runtime_error(message);
}

string clean(string path) {
    require(path.size() <= 4095 && local::valid_path(path) && path.find("//") == string::npos,
            "Use an absolute local directory without controls or '..'.");
    for (const auto &part : fs::path(path))
        require(part != "." && part.native().size() <= 255, "Invalid directory path.");
    if (path.size() > 1 && path.back() == '/')
        path.pop_back();
    return path;
}

string state_home() {
    const char *dir = g_getenv("XDG_STATE_HOME");
    return clean(dir && *dir ? dir : g_get_user_state_dir());
}

bool uuid(const string &id) {
    return id.size() == 36 && g_uuid_string_is_valid(id.c_str()) &&
           id.find_first_not_of("0123456789abcdef-") == string::npos;
}
bool hex_id(const string &id, size_t length) {
    return id.size() == length && id.find_first_not_of("0123456789abcdef") == string::npos;
}

void validate(const Record &r, const string &cwd) {
    require(uuid(r.id) && valid_draft({r.name, ":", {}}));
    bool outcome =
        (r.phase == Phase::Passed && (r.check == Check::Passed || r.check == Check::Inconclusive)) ||
        (r.phase == Phase::Failed && (r.check == Check::Failed || r.check == Check::Inconclusive)) ||
        (r.phase == Phase::Stopped && r.check == Check::Cancelled);
    if (!r.attempts)
        outcome = (r.phase == Phase::Passed || r.phase == Phase::Failed || r.phase == Phase::Stopped) &&
                  r.check == Check::NotRun && r.fingerprint.empty();
    require(outcome && (!r.changed || r.check == Check::Inconclusive));
    require(r.root.empty() ||
            (r.root != "/" && clean(r.root) == r.root && (r.root == cwd || cwd.starts_with(r.root + "/"))));
    require(r.base.empty() || (!r.root.empty() && hex_id(r.base, 40)));
    if (r.isolated && (!r.path.empty() || !r.branch.empty())) {
        require(r.branch.size() == 48 && r.branch.starts_with("temper/task-") && uuid(r.branch.substr(12)) &&
                r.path == state_home() + "/temper/worktrees/" + r.branch.substr(7) &&
                clean(r.path) == r.path && !r.base.empty());
    } else
        require(r.path.empty() && r.branch.empty() && (!r.isolated || r.phase != Phase::Passed));
    require(r.fingerprint.empty() || (!r.base.empty() && hex_id(r.fingerprint, 64)));
    if (r.check == Check::Passed && !r.root.empty())
        require(!r.fingerprint.empty());
    if (!r.accepted.empty())
        require(r.phase == Phase::Passed && !r.base.empty() && hex_id(r.accepted, 64) &&
                (r.check == Check::NotRun || (r.check == Check::Passed && r.fingerprint == r.accepted)));
}

// Walk the entire state path with directory descriptors. Only the final two
// levels (task-results and the hash of cwd) must be private to this user.
Fd storage(const string &hash, bool create, bool writing) {
    auto path = fs::path(state_home()) / "temper" / "task-results" / hash;
    Fd dir{open("/", O_PATH | O_DIRECTORY | O_CLOEXEC)};
    auto parts = path.relative_path();
    auto results = prev(parts.end(), 2);
    for (auto it = parts.begin(); it != parts.end(); ++it) {
        const auto &part = *it;
        bool last = std::next(it) == parts.end();
        auto flags = (last ? O_RDONLY : O_PATH) | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
        int next = openat(dir.fd, part.c_str(), flags);
        if (next < 0 && errno == ENOENT) {
            if (!create)
                return {-1};
            require(!mkdirat(dir.fd, part.c_str(), 0700) || errno == EEXIST, unsafe);
            next = openat(dir.fd, part.c_str(), flags);
        }
        require(next >= 0, unsafe);
        close(exchange(dir.fd, next));
        struct stat st{};
        require(!fstat(dir.fd, &st) && (st.st_uid == getuid() || st.st_uid == 0) &&
                    (!(st.st_mode & 0022) || (!st.st_uid && (st.st_mode & S_ISVTX))),
                unsafe);
        if (last || it == results)
            require(st.st_uid == getuid() && !(st.st_mode & 0077), unsafe);
    }
    require(!flock(dir.fd, (writing ? LOCK_EX : LOCK_SH) | LOCK_NB), "Task history is busy. Try again.");
    return {exchange(dir.fd, -1)};
}

// Each field is single-line UTF-8 without controls. The versioned format
// deliberately cannot hold arbitrary commands, logs or approval state.
string encode(const Record &r) {
    return to_string(r.saved) + "\t" + r.id + "\t" + to_string(int(r.phase)) + "\t" +
           to_string(int(r.check)) + "\t" + to_string(r.attempts) + "\t" + to_string(r.changed) + "\t" +
           to_string(r.isolated) + "\t" + r.name + "\t" + r.root + "\t" + r.base + "\t" + r.branch + "\t" +
           r.path + "\t" + r.fingerprint + "\t" + r.accepted + "\n";
}
template <class T> T number(string_view s) {
    T value{};
    auto [end, error] = from_chars(s.data(), s.data() + s.size(), value);
    require(error == errc{} && end == s.data() + s.size());
    return value;
}
string_view take(string_view &data, char delimiter) {
    auto end = data.find(delimiter);
    require(end != string_view::npos);
    auto field = data.substr(0, end);
    data.remove_prefix(end + 1);
    return field;
}

struct History {
    string cwd, identity, filename, header;
    Fd dir{-1}, original{-1};
    struct stat before{};
    vector<Record> rows;

    History(const string &path, bool create, bool writing)
        : cwd(clean(path)), identity(directory_id(cwd)), filename(identity + ".tsv") {
        g_autofree char *hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, cwd.c_str(), -1);
        header = string("temper-results-v1\t") + hash + "\t" + identity + "\n";
        auto folder = storage(hash, create, writing);
        dir.fd = exchange(folder.fd, -1);
        if (dir.fd < 0)
            return;
        original.fd = openat(dir.fd, filename.c_str(), O_PATH | O_CLOEXEC | O_NOFOLLOW);
        if (original.fd < 0 && errno == ENOENT)
            return;
        require(original.fd >= 0 && !fstat(original.fd, &before) && S_ISREG(before.st_mode) &&
                    before.st_uid == getuid() && before.st_nlink == 1 && (before.st_mode & 07777) == 0600,
                unsafe);
        require(before.st_size > 0 && before.st_size <= off_t(max_bytes));
        Fd file{open(("/proc/self/fd/" + to_string(original.fd)).c_str(), O_RDONLY | O_CLOEXEC)};
        require(file.fd >= 0, unsafe);
        string data(before.st_size, 0);
        size_t offset = 0;
        while (offset < data.size()) {
            auto n = read(file.fd, data.data() + offset, data.size() - offset);
            if (n < 0 && errno == EINTR)
                continue;
            require(n > 0, stale);
            offset += n;
        }
        decode(data);
        verify();
    }

    void decode(string_view data) {
        require(data.starts_with(header));
        data.remove_prefix(header.size());
        set<string> ids;
        while (!data.empty()) {
            require(rows.size() < limit);
            auto line = take(data, '\n');
            auto fields = line;
            auto field = [&] { return take(fields, '\t'); };
            Record r;
            r.directory_id = identity;
            r.saved = number<int64_t>(field());
            r.id = field();
            r.phase = Phase(number<int>(field()));
            r.check = Check(number<int>(field()));
            r.attempts = number<unsigned>(field());
            r.changed = number<unsigned>(field());
            r.isolated = number<unsigned>(field());
            r.name = field();
            r.root = field();
            r.base = field();
            r.branch = field();
            r.path = field();
            r.fingerprint = field();
            r.accepted = fields;
            validate(r, cwd);
            require(r.saved > 0 && r.saved <= last_timestamp && ids.insert(r.id).second &&
                    (rows.empty() || rows.back().saved > r.saved) && encode(r) == string(line) + "\n");
            rows.push_back(std::move(r));
        }
        require(!rows.empty());
    }

    void verify() const {
        require(directory_id(cwd) == identity, stale);
        struct stat st{};
        if (fstatat(dir.fd, filename.c_str(), &st, AT_SYMLINK_NOFOLLOW))
            return require(errno == ENOENT && original.fd < 0, stale);
        require(original.fd >= 0 && st.st_dev == before.st_dev && st.st_ino == before.st_ino &&
                    st.st_ctim.tv_sec == before.st_ctim.tv_sec &&
                    st.st_ctim.tv_nsec == before.st_ctim.tv_nsec && st.st_size == before.st_size,
                stale);
    }

    void publish() const {
        if (rows.empty()) {
            verify();
            require(!unlinkat(dir.fd, filename.c_str(), 0), "Cannot delete task history.");
        } else {
            string bytes = header;
            for (auto &row : rows)
                bytes += encode(row);
            require(bytes.size() <= max_bytes);
            g_autofree char *temp = g_uuid_string_random();
            Fd file{openat(dir.fd, temp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600)};
            require(file.fd >= 0, failed);
            try {
                size_t offset = 0;
                while (offset < bytes.size()) {
                    auto n = write(file.fd, bytes.data() + offset, bytes.size() - offset);
                    if (n < 0 && errno == EINTR)
                        continue;
                    require(n > 0, failed);
                    offset += n;
                }
                require(!fchmod(file.fd, 0600) && !fsync(file.fd), failed);
                verify();
                require(!renameat2(dir.fd, temp, dir.fd, filename.c_str(),
                                   original.fd < 0 ? RENAME_NOREPLACE : 0),
                        failed);
            } catch (...) {
                unlinkat(dir.fd, temp, 0);
                throw;
            }
        }
        require(!fsync(dir.fd), "History changed, but disk sync failed. Reopen history to check it.");
    }
};
} // namespace

string directory_id(const string &cwd) {
    Fd dir{local::lookup(clean(cwd))};
    struct stat st{};
    require(dir.fd >= 0 && !fstat(dir.fd, &st) && S_ISDIR(st.st_mode) &&
                !faccessat(dir.fd, ".", X_OK, AT_EACCESS),
            "Choose an accessible local task directory without symbolic links.");
    return to_string(st.st_dev) + ":" + to_string(st.st_ino);
}

vector<Record> list(const string &cwd) {
    return History(cwd, false, false).rows;
}

Record save(const string &cwd, const Record &record) {
    Record next = record;
    auto path = clean(cwd);
    validate(next, path);
    History h(path, true, true);
    require((next.saved == 0 && next.directory_id.empty()) || next.directory_id == h.identity, stale);
    auto it = ranges::find(h.rows, next.id, &Record::id);
    if (it == h.rows.end())
        require(!next.saved, stale);
    else
        require(next.saved == it->saved, stale);
    next.directory_id = h.identity;
    next.saved = max<int64_t>(g_get_real_time(), h.rows.empty() ? 1 : h.rows.front().saved + 1);
    require(next.saved <= last_timestamp);
    if (it != h.rows.end())
        h.rows.erase(it);
    require(h.rows.size() < limit, "This directory has 128 saved results. Delete one before saving another.");
    h.rows.insert(h.rows.begin(), next);
    h.publish();
    return next;
}

void erase(const string &cwd, const Record &record) {
    History h(cwd, false, true);
    auto it = ranges::find(h.rows, record);
    require(it != h.rows.end(), stale);
    h.rows.erase(it);
    h.publish();
}
} // namespace temper::task_history
