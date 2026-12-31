#include "saved_windows.hpp"
#include "config.hpp"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace temper;

int main() {
    auto profile = (fs::temp_directory_path() / "temper-saved.XXXXXX").string();
    assert(mkdtemp(profile.data()));
    assert(!setenv("XDG_STATE_HOME", profile.c_str(), 1));
    const auto dir = fs::path(state_dir()) / "windows";
    assert(saved_window_list().empty() && !fs::exists(dir));
    fs::create_directories(dir);
    fs::permissions(dir, fs::perms::owner_all);
    auto path = dir / "1.ini";
    auto write = [&](const std::string &title) {
        std::ofstream(path) << "[Window]\nversion=1\ntabs=2\n[Tab 1]\nname=" << title << R"(
active=true
[Node 1]
type=columns
[Node 2]
type=rows
[Node 3]
type=shell
cwd=/not-shown
[Node 4]
type=block
[Node 5]
type=chat
[Tab 2]
name=also-private
[Node 6]
type=unified
)";
        fs::permissions(path, fs::perms::owner_read | fs::perms::owner_write);
    };
    auto open = [](const std::string &version, unsigned tab = 2) {
        char app[] = "temper", opt[] = "--restore-window=1", arg[] = "--restore-tab=2";
        char *args[] = {app, opt, arg, nullptr};
        Launch launch;
        int code = parse_cli(tab ? 3 : 2, args, launch, version.c_str());
        assert((code == -1) == static_cast<bool>(launch.request));
        return launch.request;
    };
    write("private-A");
    auto list = saved_window_list();
    assert(list.size() == 1);
    const auto &first = list.front();
    assert(first.id == 1 && !first.revision.empty() && first.pages.size() == 2);
    assert(first.revision.find("private") == std::string::npos &&
           first.modified.find("private") == std::string::npos);
    assert(first.pages[0].active && !first.pages[1].active);
    using enum SavedSplit;
    assert((first.pages[0].nodes == std::vector{Columns, Rows, Pane, Pane, Pane}));
    assert((first.pages[1].nodes == std::vector{Pane}));
    assert(check_saved_window(first, 0).empty() && check_saved_window(first, 2).empty());
    assert(!check_saved_window(first, 3).empty());
    assert(!open("") && !open("stale"));
    {
        auto lease = open(first.revision);
        assert(lease);
        assert(saved_window_list().empty() && !check_saved_window(first, 0).empty());
        assert(!open(first.revision));
    }
    assert(check_saved_window(first, 2).empty());

    // Rewrite only the private title after the parent approved the layout.
    // Preserve the length, pane counts, tab indices and modification time.
    auto modified = fs::last_write_time(path);
    write("private-B");
    fs::last_write_time(path, modified);
    assert(!open(first.revision));
    assert(!check_saved_window(first, 2).empty());
    auto second = saved_window_list().at(0);
    assert(first.revision != second.revision);
    assert(open(second.revision, 0));
    fs::rename(path, dir / "previous");
    write("private-B");
    fs::last_write_time(path, modified);
    assert(!open(second.revision) && !check_saved_window(second, 0).empty());
    auto current = saved_window_list().at(0);
    std::ofstream(path) << "[Window]\nversion=1\ntabs=1\n[Tab 1]\nactive=false\n[Node 1]\ntype=block\n";
    assert(saved_window_list().at(0).pages.at(0).active);
    fs::permissions(path, fs::perms::others_read, fs::perm_options::add);
    assert(saved_window_list().empty() && !open(current.revision));
    fs::remove_all(profile);
}
