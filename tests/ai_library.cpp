#include "ai_library.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <glib.h>
#include <sys/stat.h>

using namespace temper::chats;
namespace fs = std::filesystem;

template <class Action> void must_fail(Action action) {
    try {
        action();
    } catch (const std::runtime_error &) {
        return;
    }
    assert(false);
}

int main() {
    auto *base = g_dir_make_tmp("temper-chat-test-XXXXXX", nullptr);
    assert(base);
    g_setenv("XDG_STATE_HOME", base, true);
    const auto dir = fs::path(base) / "temper" / "chats";
    const auto file = dir / "library.ini";
    assert(list().empty() && !fs::exists(dir));
    Chat first;
    must_fail([&] { save(first); });
    first.messages = {{"user", "测试\nsecond line"}, {"assistant", "Sample reply\npassword = example\nend"}};
    save(first);
    assert(!first.id.empty() && first.title == "测试");
    assert(first.matches("REPLY") && first.matches("测试") && !first.matches("example"));
    assert(list().at(0).messages == first.messages);
    struct stat info{};
    assert(stat(file.c_str(), &info) == 0 && !(info.st_mode & 0077));
    assert(stat(dir.c_str(), &info) == 0 && !(info.st_mode & 0077));
    auto stale = first;
    first.title = "Renamed";
    first.archived = true;
    save(first);
    must_fail([&] { erase(stale); });
    must_fail([&] { save(stale); });
    auto saved = list();
    assert(saved.size() == 1 && saved.front().archived && saved.front().title == "Renamed");
    Chat second;
    second.messages = {{"user", "other"}, {"assistant", "content"}};
    save(second);
    saved = list();
    assert(saved.size() == 2 && saved.front().id == second.id);
    erase(first);
    assert(list().size() == 1);
    erase(second);
    assert(!fs::exists(file));
    must_fail([&] { save(second); });
    fs::create_symlink("other", file);
    must_fail([&] { save(first); });
    assert(!fs::exists(dir / "other"));
    fs::remove(file);
    std::ofstream(file) << "invalid file";
    chmod(file.c_str(), 0600);
    must_fail([] { list(); });
    fs::remove_all(base);
    g_free(base);
}
