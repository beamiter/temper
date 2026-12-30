#include "task_plan.hpp"

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <glib.h>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <sys/stat.h>
#include <toml++/toml.h>
#include <unistd.h>

namespace temper {
namespace {
using std::string;
using Error = std::runtime_error;
constexpr size_t max_bytes = 4 * 1024 * 1024;

bool plain(const string &s, size_t limit) {
    if (s.size() > limit * 4 || !g_utf8_validate(s.data(), s.size(), nullptr))
        return false;
    bool nonspace = false;
    for (auto *p = s.c_str(); *p; p = g_utf8_next_char(p)) {
        auto c = g_utf8_get_char(p);
        if (!limit-- || !g_unichar_isprint(c) || g_unichar_type(c) == G_UNICODE_FORMAT || c == 0x2028 ||
            c == 0x2029)
            return false;
        nonspace |= !g_unichar_isspace(c);
    }
    return nonspace;
}

bool valid_name(const string &name) {
    return name.size() <= 160 && plain(name, 64) && name[0] != '.' && name.front() != ' ' &&
           name.back() != ' ' && name.find('/') == string::npos && name.find('\\') == string::npos;
}

string directory(const string &cwd, bool create) {
    if (!cwd.starts_with('/') || !plain(cwd, 4096))
        throw Error("Invalid working directory");
    auto *id = g_compute_checksum_for_string(G_CHECKSUM_SHA256, cwd.c_str(), -1);
    auto path = string(g_get_user_state_dir()) + "/temper/task-plans";
    for (auto &dir : {path, path + "/" + id}) {
        struct stat st{};
        if (create && g_mkdir_with_parents(dir.c_str(), 0700) != 0) {
            g_free(id);
            throw Error("Cannot create task storage");
        }
        if (lstat(dir.c_str(), &st) != 0) {
            bool missing = errno == ENOENT;
            g_free(id);
            if (!create && missing)
                return {};
            throw Error("Cannot access task storage");
        }
        if (!S_ISDIR(st.st_mode) || st.st_uid != getuid() || (st.st_mode & 0077)) {
            g_free(id);
            throw Error("Task storage must be a private directory");
        }
    }
    path += "/" + string(id) + "/";
    g_free(id);
    return path;
}

bool private_file(const struct stat &st) {
    return S_ISREG(st.st_mode) && st.st_nlink == 1 && st.st_uid == getuid() && !(st.st_mode & 0077);
}

string plan_file(const string &cwd, const string &name, bool write) {
    if (!valid_name(name))
        throw Error("Use a short list name without path separators");
    auto dir = directory(cwd, write);
    if (dir.empty())
        throw Error("No saved task lists");
    return dir + name + ".toml";
}

string read_file(const string &path) {
    struct Descriptor {
        int fd;
        ~Descriptor() {
            if (fd >= 0)
                close(fd);
        }
    } file{open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC)};
    struct stat st{};
    if (file.fd < 0 || fstat(file.fd, &st) || !private_file(st) || st.st_size <= 0 ||
        st.st_size > off_t(max_bytes))
        throw Error("Expected a private task list under 4 MiB");
    string data(st.st_size + 1, 0);
    size_t n = 0;
    while (n < data.size()) {
        auto got = read(file.fd, data.data() + n, data.size() - n);
        if (got < 0 && errno == EINTR)
            continue;
        if (got < 0)
            throw Error("Cannot read task list");
        if (got == 0)
            break;
        n += got;
    }
    if (n != size_t(st.st_size))
        throw Error("Task list changed. Reload to try again.");
    data.resize(n);
    return data;
}
} // namespace

bool valid_draft(const TaskDraft &d) {
    return plain(d.name, 120) && plain(d.command, 4096) && (d.check.empty() || plain(d.check, 4096));
}

std::vector<string> task_lists(const string &cwd) {
    auto path = directory(cwd, false);
    if (path.empty())
        return {};
    std::unique_ptr<GDir, decltype(&g_dir_close)> dir(g_dir_open(path.c_str(), 0, nullptr), g_dir_close);
    if (!dir)
        throw Error("Cannot list task storage");
    std::vector<string> names;
    while (const char *entry = g_dir_read_name(dir.get())) {
        string file = entry;
        if (!file.ends_with(".toml"))
            continue;
        auto name = file.substr(0, file.size() - 5);
        struct stat st{};
        if (valid_name(name) && !lstat((path + file).c_str(), &st) && private_file(st))
            names.push_back(name);
        if (names.size() > 256)
            throw Error("More than 256 saved task lists");
    }
    std::ranges::sort(names);
    return names;
}

void save_task_plan(const string &cwd, const string &name, const TaskPlan &tasks) {
    if (tasks.empty() || tasks.size() > 48 || !std::ranges::all_of(tasks, valid_draft))
        throw Error("Expected 1 to 48 valid task drafts");
    auto path = plan_file(cwd, name, true);
    struct stat st{};
    if (lstat(path.c_str(), &st) == 0 ? !private_file(st) : errno != ENOENT)
        throw Error("Cannot replace this task file");
    toml::array items;
    for (auto &t : tasks) {
        toml::table item{{"name", t.name}, {"command", t.command}, {"check", t.check}};
        // Keep ordinary drafts readable by earlier versions. Only store the
        // isolation request. The actual worktree must be planned and approved again.
        if (t.isolated)
            item.insert("isolated", true);
        items.push_back(std::move(item));
    }
    toml::table root{{"version", 1}, {"directory", cwd}, {"tasks", std::move(items)}};
    std::ostringstream out;
    out << root;
    auto data = out.str();
    if (data.size() > max_bytes ||
        !g_file_set_contents_full(
            path.c_str(), data.data(), data.size(),
            GFileSetContentsFlags(G_FILE_SET_CONTENTS_CONSISTENT | G_FILE_SET_CONTENTS_DURABLE), 0600,
            nullptr))
        throw Error("Cannot save task list");
}

TaskPlan load_task_plan(const string &cwd, const string &name) try {
    // Validate the complete file before replacing any of the window's jobs.
    // No phase, approval, result, or failure policy can be supplied by a file.
    auto table = toml::parse(read_file(plan_file(cwd, name, false)));
    auto *items = table["tasks"].as_array();
    if (table.size() != 3 || table["version"].value_exact<int64_t>() != 1 ||
        table["directory"].value_exact<string>() != cwd || !items || items->empty() || items->size() > 48)
        throw Error("Invalid list version, directory or task count");
    TaskPlan plan;
    for (auto &item : *items) {
        auto *t = item.as_table();
        auto *isolated = t ? t->get("isolated") : nullptr;
        if (!t || t->size() != (isolated ? 4u : 3u) || !(*t)["name"].is_string() ||
            !(*t)["command"].is_string() || !(*t)["check"].is_string() ||
            (isolated && !isolated->is_boolean()))
            throw Error("Invalid task fields");
        TaskDraft d{(*t)["name"].as_string()->get(), (*t)["command"].as_string()->get(),
                    (*t)["check"].as_string()->get(), isolated && isolated->as_boolean()->get()};
        if (!valid_draft(d))
            throw Error("Invalid task command or name");
        plan.push_back(std::move(d));
    }
    return plan;
} catch (const toml::parse_error &) {
    throw Error("Invalid task list format");
}
} // namespace temper
