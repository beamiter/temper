#include "file_ops.hpp"
#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <glib.h>
#include <iterator>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {
using namespace std;
using namespace temper::file_ops;
namespace fs = std::filesystem;

string read(const fs::path &path) {
    ifstream file(path);
    assert(file);
    return string(istreambuf_iterator<char>(file), {});
}
struct stat info(const fs::path &path) {
    struct stat result{};
    assert(!lstat(path.c_str(), &result));
    return result;
}
void ok(const Request &request) {
    auto error = run(request);
    assert(error.empty());
}
void denied(const Request &request) {
    auto error = run(request);
    assert(!error.empty() && g_utf8_validate(error.data(), error.size(), nullptr));
}

void paste_batch(const fs::path &dir) {
    auto src = dir / "batch", dest = dir / "target";
    fs::create_directories(src);
    fs::create_directories(dest);
    auto parent = info(dest);
    vector<Request> jobs;
    for (auto name : {"a", "b", "c", "d"}) {
        auto source = src / name;
        ofstream(source) << name;
        auto st = info(source);
        jobs.push_back(
            {Action::Move, source, dest / name, st.st_dev, st.st_ino, parent.st_dev, parent.st_ino});
    }
    ofstream(dest / "a") << "existing";
    fs::rename(src / "c", src / "original");
    ofstream(src / "c") << "replacement";
    auto result = run_batch(jobs);
    assert(!result.error.empty() && result.completed.size() == 1 && result.conflicts.size() == 1);
    assert(result.completed.front().source == src / "b" && result.conflicts.front() == dest / "a");
    assert(read(dest / "a") == "existing" && read(src / "a") == "a" && read(dest / "b") == "b");
    assert(!fs::exists(src / "b") && read(src / "c") == "replacement" && read(src / "d") == "d");
    assert(!fs::exists(dest / "d"));

    // A replacement destination must not be counted as several conflicts.
    fs::rename(dest, dir / "previous-target");
    fs::create_directory(dest);
    ofstream(dest / "a") << "new";
    result = run_batch({jobs.front(), jobs.back()});
    assert(!result.error.empty() && result.conflicts.empty() && result.completed.empty());
    assert(read(dest / "a") == "new" && read(src / "d") == "d" && !fs::exists(dest / "d"));
    result = run_batch({jobs.front()});
    assert(!result.error.empty() && result.conflicts.empty());
}

void basic(const fs::path &dir) {
    auto file = dir / "file", folder = dir / "目录", moved = folder / "带 空格", renamed = folder / "renamed";
    ok({Action::NewFile, {}, file});
    ok({Action::NewFolder, {}, folder});
    assert(fs::is_empty(file) && !(info(file).st_mode & 077) && !(info(folder).st_mode & 077));
    ofstream(file) << "must stay";
    denied({Action::NewFile, {}, file});
    denied({Action::NewFolder, {}, folder});
    denied({Action::Rename, file, moved});
    ok({Action::Move, file, moved});
    assert(!fs::exists(file));
    ok({Action::Rename, moved, renamed});
    ok({Action::Copy, renamed, file});
    ofstream(renamed) << "updated";
    for (auto action : {Action::Copy, Action::Move, Action::Rename})
        denied({action, renamed, file});
    assert(read(file) == "must stay" && read(renamed) == "updated");
    auto other = dir / "other";
    ok({Action::Copy, folder, other});
    assert(read(other / "renamed") == "updated");
    for (auto action : {Action::Move, Action::Copy})
        denied({action, folder, folder / "inside"});
    assert(!fs::exists(folder / "inside"));
    denied({Action::NewFile, file, folder / "new"});
    denied({Action::Trash, file, folder});
    assert(fs::exists(file));
}

void unsafe_paths(const fs::path &dir) {
    fs::create_directory(dir / "sub");
    for (auto &path :
         vector<string>{"", "/", "relative", "./file", "//", dir.string() + "/", dir.string() + "/bad/",
                        dir.string() + "//extra", dir.string() + "/.", dir.string() + "/sub/../name",
                        dir.string() + "/a\t", dir.string() + "/a\u202e", dir.string() + "/a\xff",
                        dir.string() + string("/test\0name", 10)})
        denied({Action::NewFile, {}, path});
    auto folder = dir / "unsafe", link = dir / "alias", target = dir / "target", output = dir / "output";
    fs::create_directory(folder);
    ofstream(target) << "unchanged";
    fs::create_directory_symlink(folder, link);
    ofstream(folder / "valid") << "first";
    fs::create_symlink(target, folder / "link");
    denied({Action::Copy, folder, output});
    denied({Action::NewFile, {}, link / "extra"});
    denied({Action::Copy, link / "valid", output});
    denied({Action::Copy, target, link / "extra"});
    denied({Action::NewFile, {}, folder / "link"});
    for (auto action : {Action::Rename, Action::Move, Action::Copy}) {
        denied({action, folder / "link", output});
        denied({action, target, folder / "link"});
    }
    denied({Action::Trash, folder / "link", {}});
    fs::remove(folder / "link");
    assert(!mkfifo((folder / "pipe").c_str(), 0600));
    denied({Action::Copy, folder / "pipe", output});
    denied({Action::Copy, folder, output});
    denied({Action::Trash, folder / "pipe", {}});
    fs::remove(folder / "pipe");
    fs::resize_file(folder / "valid", (256ULL << 20) + 1);
    denied({Action::Copy, folder, output});
    fs::resize_file(folder / "valid", 0);
    auto nested = folder;
    for (int i = 0; i < 17; ++i)
        fs::create_directory(nested /= "level");
    denied({Action::Copy, folder, output});
    assert(read(target) == "unchanged" && !fs::exists(folder / "extra") && !fs::exists(output));
    for (auto &entry : fs::directory_iterator(dir))
        assert(!entry.path().filename().string().starts_with(".temper-copy-"));
}

void stale(const fs::path &dir) {
    auto file = dir / "old", folder = dir / "destination", child = folder / "new";
    ofstream(file) << "old";
    fs::create_directory(folder);
    auto original = info(file), parent = info(folder);
    ok({Action::Copy, file, folder / "verified", original.st_dev, original.st_ino, parent.st_dev,
        parent.st_ino});
    fs::rename(file, dir / "old-preserved");
    ofstream(file) << "replacement";
    for (auto action : {Action::Copy, Action::Move, Action::Rename})
        denied({action, file, dir / "unexpected", original.st_dev, original.st_ino});
    denied({Action::Trash, file, {}, original.st_dev, original.st_ino});
    fs::rename(folder, dir / "moved-folder");
    fs::create_directory(folder);
    for (auto action : {Action::NewFile, Action::NewFolder})
        denied({action, {}, child, 0, 0, parent.st_dev, parent.st_ino});
    for (auto action : {Action::Copy, Action::Move})
        denied({action, file, child, 0, 0, parent.st_dev, parent.st_ino});
    assert(read(file) == "replacement" && fs::is_empty(folder));
}
} // namespace

int main() {
    char pattern[] = "/tmp/temper-files-XXXXXX";
    assert(mkdtemp(pattern));
    auto root = fs::canonical(pattern);
    auto data = root / "data", files = root / "files";
    fs::create_directory(data);
    fs::create_directory(files);
    assert(g_setenv("HOME", root.c_str(), true));
    assert(g_setenv("XDG_DATA_HOME", data.c_str(), true));
    assert(g_setenv("XDG_CONFIG_HOME", (root / "config").c_str(), true));
    assert(g_setenv("XDG_CACHE_HOME", (root / "cache").c_str(), true));
    assert(g_setenv("GIO_USE_VFS", "local", true));
    assert(root == g_get_home_dir() && data == g_get_user_data_dir());
    fs::current_path(files);
    basic(files);
    paste_batch(files / "queue");
    unsafe_paths(files);
    stale(files);
    auto item = files / "trash-me";
    ofstream(item) << "recoverable";
    auto result = run({Action::Trash, item, {}});
    if (result.empty()) {
        assert(!fs::exists(item) && read(data / "Trash/files/trash-me") == "recoverable");
        assert(fs::exists(data / "Trash/info/trash-me.trashinfo"));
    } else {
        // The backing filesystem may have no Trash support. Never fall back to deletion.
        assert(read(item) == "recoverable");
    }
    fs::current_path("/");
    fs::remove_all(root);
}
