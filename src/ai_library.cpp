#include "ai_library.hpp"
#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <glib.h>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace temper::chats {
using std::runtime_error;
using std::string;
// Exclude whole lines rather than trying to infer where a credential ends.
// This is a heuristic. The user can edit the exact prompt before sending it.
string redact(const string &input) {
    std::istringstream lines(input);
    string result, line;
    bool key = false, first = true;
    while (std::getline(lines, line)) {
        auto lower = line;
        std::ranges::transform(lower, lower.begin(), [](char c) { return g_ascii_tolower(c); });
        if (lower.find("-----begin") != string::npos && lower.find("private key") != string::npos)
            key = true;
        auto compact = lower;
        std::erase_if(compact, [](char ch) { return ch == ' ' || ch == '\t' || ch == '"' || ch == '\''; });
        bool hide = key || (line.find("://") != string::npos && line.find('@') != string::npos);
        for (auto hint :
             {"password=", "passwd=",     "password:",         "secret=", "secret:",        "token=",
              "token:",    "api_key",     "api-key",           "apikey",  "authorization:", "bearer ",
              "ghp_",      "github_pat_", "sk-proj-",          "sk-ant-", "aws_access_key", "sshpass ",
              "curl -u ",  "cookie:",     "-----begin private"})
            if (lower.find(hint) != string::npos || compact.find(hint) != string::npos)
                hide = true;
        auto prefix = lower.find("sk-");
        if (prefix != string::npos && (prefix == 0 || !g_ascii_isalnum(lower[prefix - 1])) &&
            lower.size() - prefix >= 18)
            hide = true;
        if (!first)
            result.push_back('\n');
        first = false;
        result += hide ? "[redacted]" : line;
        if (lower.find("-----end") != string::npos)
            key = false;
    }
    if (input.ends_with('\n'))
        result.push_back('\n');
    return result;
}

namespace {
constexpr size_t max_bytes = 8 * 1024 * 1024;
constexpr size_t max_chats = 50;
constexpr size_t max_messages = 100;

string take(char *s) {
    if (!s)
        throw runtime_error("Invalid saved chat.");
    string value(s);
    g_free(s);
    return value;
}

string fold(const string &s) {
    return take(g_utf8_casefold(s.c_str(), -1));
}

struct File {
    int fd;
    explicit File(int value) : fd(value) {}
    File(const File &) = delete;
    File &operator=(const File &) = delete;
    ~File() {
        if (fd >= 0)
            close(fd);
    }
    bool safe() const {
        struct stat info{};
        return fd >= 0 && fstat(fd, &info) == 0 && S_ISREG(info.st_mode) && info.st_uid == geteuid() &&
               info.st_nlink == 1 && !(info.st_mode & 0077);
    }
};

using KeyFile = std::unique_ptr<GKeyFile, decltype(&g_key_file_unref)>;

std::vector<Chat> decode(const string &bytes) {
    KeyFile k(g_key_file_new(), g_key_file_unref);
    if (!g_key_file_load_from_data(k.get(), bytes.c_str(), bytes.size(), G_KEY_FILE_NONE, nullptr))
        throw runtime_error("Unreadable chat library.");
    std::vector<Chat> result;
    gsize count = 0;
    std::unique_ptr<char *, decltype(&g_strfreev)> groups(g_key_file_get_groups(k.get(), &count), g_strfreev);
    if (count > max_chats)
        throw runtime_error("Invalid chat count.");
    for (gsize i = 0; i < count; i++) {
        const char *id = groups.get()[i];
        auto n = g_key_file_get_integer(k.get(), id, "count", nullptr);
        if (!g_uuid_string_is_valid(id) || n < 2 || n % 2 || n > int(max_messages))
            throw runtime_error("Invalid saved chat.");
        Chat chat;
        chat.id = id;
        chat.title = redact(take(g_key_file_get_string(k.get(), id, "title", nullptr)));
        chat.archived = g_key_file_get_boolean(k.get(), id, "archived", nullptr);
        chat.modified = g_key_file_get_int64(k.get(), id, "modified", nullptr);
        for (int j = 0; j < n; j++) {
            auto content = take(g_key_file_get_string(k.get(), id, std::to_string(j).c_str(), nullptr));
            chat.messages.emplace_back(j % 2 ? "assistant" : "user", redact(content));
        }
        result.push_back(std::move(chat));
    }
    return result;
}

string encode(const std::vector<Chat> &entries) {
    KeyFile k(g_key_file_new(), g_key_file_unref);
    for (const auto &chat : entries) {
        const char *id = chat.id.c_str();
        g_key_file_set_string(k.get(), id, "title", chat.title.c_str());
        g_key_file_set_int64(k.get(), id, "modified", chat.modified);
        g_key_file_set_boolean(k.get(), id, "archived", chat.archived);
        g_key_file_set_integer(k.get(), id, "count", int(chat.messages.size()));
        for (size_t n = 0; n < chat.messages.size(); n++)
            g_key_file_set_string(k.get(), id, std::to_string(n).c_str(), chat.messages[n].second.c_str());
    }
    auto data = take(g_key_file_to_data(k.get(), nullptr, nullptr));
    if (data.size() > max_bytes)
        throw runtime_error("Chat library exceeds 8 MiB. Save fewer messages.");
    return data;
}

const string path() {
    return string(g_get_user_state_dir()) + "/temper/chats";
}

void update(Chat &chat, bool remove) {
    const string dir = path();
    if (g_mkdir_with_parents(dir.c_str(), 0700))
        throw runtime_error("Cannot create chat directory.");
    struct stat st{};
    if (lstat(dir.c_str(), &st) || !S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 0077))
        throw runtime_error("Chat directory must be private.");
    File lock(open((dir + "/.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600));
    if (!lock.safe() || flock(lock.fd, LOCK_EX | LOCK_NB))
        throw runtime_error("Chat library is busy.");
    auto entries = list();
    if (!chat.id.empty()) {
        auto found = std::ranges::find(entries, chat.id, &Chat::id);
        if (found == entries.end() || found->modified != chat.modified)
            throw runtime_error("Saved chat changed. Open Chats again.");
        entries.erase(found);
    } else {
        if (remove)
            throw runtime_error("No saved chat selected.");
        if (entries.size() >= max_chats)
            throw runtime_error("Chat library is full. Delete a chat first.");
        chat.id = take(g_uuid_string_random());
    }
    if (!remove) {
        chat.modified = std::max(g_get_real_time(), chat.modified + 1);
        entries.insert(entries.begin(), chat);
    }
    auto file = dir + "/library.ini";
    if (entries.empty()) {
        if (unlink(file.c_str()))
            throw runtime_error("Cannot delete chat.");
    } else {
        auto data = encode(entries);
        auto flags = GFileSetContentsFlags(G_FILE_SET_CONTENTS_CONSISTENT | G_FILE_SET_CONTENTS_DURABLE);
        if (!g_file_set_contents_full(file.c_str(), data.c_str(), data.size(), flags, 0600, nullptr))
            throw runtime_error("Cannot save chat library.");
    }
}
} // namespace

std::vector<Chat> list() {
    auto dir = path();
    struct stat st{};
    if (lstat(dir.c_str(), &st)) {
        if (errno == ENOENT)
            return {};
        throw runtime_error("Cannot open chat directory.");
    }
    if (!S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 0077))
        throw runtime_error("Chat directory must be private.");
    File file(open((dir + "/library.ini").c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW));
    if (file.fd < 0 && errno == ENOENT)
        return {};
    if (!file.safe() || fstat(file.fd, &st) || st.st_size <= 0 || st.st_size > off_t(max_bytes))
        throw runtime_error("Cannot read chat library safely.");
    string bytes(st.st_size, '\0');
    size_t offset = 0;
    while (offset < bytes.size()) {
        auto n = read(file.fd, bytes.data() + offset, bytes.size() - offset);
        if (n <= 0)
            throw runtime_error("Cannot read chat library.");
        offset += n;
    }
    return decode(bytes);
}

bool Chat::matches(const string &query) const {
    if (query.empty())
        return true;
    auto needle = fold(query);
    if (fold(title).find(needle) != string::npos)
        return true;
    for (const auto &message : messages)
        if (fold(message.second).find(needle) != string::npos)
            return true;
    return false;
}

string initial_title(const Messages &messages) {
    if (messages.empty())
        return "New chat";
    auto title = redact(messages.front().second);
    title = title.substr(0, title.find_first_of("\r\n\t"));
    if (g_utf8_strlen(title.c_str(), -1) > 60)
        title = take(g_utf8_substring(title.c_str(), 0, 60));
    return title.empty() ? "New chat" : title;
}

void save(Chat &chat) {
    Chat next = chat;
    if (next.messages.empty() || next.messages.size() % 2 || next.messages.size() > max_messages)
        throw runtime_error("Save 1–50 complete exchanges.");
    if (next.title.empty())
        next.title = initial_title(next.messages);
    if (next.title.size() > 512 || next.title.find_first_of("\r\n\t") != string::npos)
        throw runtime_error("Choose a shorter one-line title.");
    next.title = redact(next.title);
    for (size_t i = 0; i < next.messages.size(); i++) {
        auto &[role, content] = next.messages[i];
        if (role != (i % 2 ? "assistant" : "user") || content.empty())
            throw runtime_error("Invalid conversation.");
        content = redact(content);
    }
    update(next, false);
    chat = std::move(next);
}

void erase(const Chat &chat) {
    Chat copy = chat;
    update(copy, true);
}
} // namespace temper::chats
