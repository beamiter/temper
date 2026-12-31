#include "task_history.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {
using namespace std;
namespace fs = std::filesystem;
using namespace temper;
namespace history = temper::task_history;
using history::Record;

void rejects(auto action) {
    try {
        action();
    } catch (const runtime_error &e) {
        assert(*e.what() && g_utf8_validate(e.what(), -1, nullptr));
        return;
    }
    assert(false);
}

Record sample() {
    g_autofree char *id = g_uuid_string_random();
    Record r;
    r.id = id;
    r.name = "检查 'login'";
    return r;
}

void records(const fs::path &home) {
    auto cwd = home / "repo" / "sub";
    fs::create_directories(cwd);
    auto draft = sample();
    assert(history::list(cwd).empty() && !fs::exists(home / "state"));
    auto first = history::save(cwd, draft);
    assert(first.directory_id == history::directory_id(cwd) && first.saved > 0);
    rejects([&] { history::save(cwd, draft); });
    auto second = history::save(cwd, sample());
    assert(history::list(cwd / "") == vector<Record>({second, first}));
    auto update = first;
    update.check = TaskCheck::Passed;
    update.attempts = 1;
    auto latest = history::save(cwd, update);
    assert(latest.saved > second.saved && history::list(cwd) == vector<Record>({latest, second}));
    rejects([&] { history::save(cwd, first); });
    rejects([&] { history::erase(cwd, first); });
    history::erase(cwd, second);
    rejects([&] { history::save(cwd, second); });
    assert(history::list(home).empty());
    rejects([&] { history::erase(home, latest); });

    // The same spelling can refer to another directory without granting it
    // the old records, or letting stale windows write into the replacement.
    fs::rename(cwd, home / "old");
    rejects([&] { history::directory_id(cwd); });
    fs::create_directory(cwd);
    assert(history::list(cwd).empty() && history::list(home / "old").empty());
    rejects([&] { history::save(cwd, latest); });
    rejects([&] { history::erase(cwd, latest); });
    draft.directory_id = latest.directory_id;
    rejects([&] { history::save(cwd, draft); });
    history::save(cwd, sample());
    fs::remove(cwd);
    fs::rename(home / "old", cwd);
    assert(history::list(cwd) == vector<Record>{latest});
    history::erase(cwd, latest);
    assert(history::list(cwd).empty());
    fs::create_directory_symlink(home / "repo", home / "alias");
    for (auto bad : {home / "alias/sub", home / "repo/../repo/sub", home / "missing", fs::path("relative")})
        rejects([&] { history::list(bad); });

    auto save = [&](Record r) {
        r.id = sample().id;
        auto saved = history::save(cwd, r);
        assert(history::list(cwd).front() == saved);
    };
    auto git = sample();
    git.root = home / "repo";
    save(git); // Git without HEAD
    git.base = string(40, 'a');
    git.accepted = string(64, 'b');
    save(git); // Manual review without a verification recipe
    git.attempts = 3;
    git.check = TaskCheck::Passed;
    git.fingerprint = git.accepted;
    git.isolated = true;
    auto name = "task-" + sample().id;
    git.branch = "temper/" + name;
    git.path = home / "state/temper/worktrees" / name;
    save(git); // A retained result can outlive the checkout.
    auto invalid = [&](auto mutate) {
        auto change = git;
        mutate(change);
        rejects([&] { save(change); });
    };
    invalid([](Record &r) { r.name = "bad\tname"; });
    invalid([](Record &r) { r.name = "abc\u202e"; });
    invalid([](Record &r) { r.base.pop_back(); });
    invalid([](Record &r) { r.accepted[1] = 'c'; });
    invalid([](Record &r) { r.fingerprint[0] = 'X'; });
    invalid([](Record &r) { r.phase = TaskPhase::Skipped; });
    invalid([](Record &r) { r.phase = TaskPhase::Checking; });
    invalid([](Record &r) { r.check = TaskCheck::Running; });
    invalid([](Record &r) { r.attempts = 0; });
    invalid([](Record &r) { r.changed = true; });
    invalid([](Record &r) { r.root += "-other"; });
    invalid([](Record &r) { r.branch += "/.."; });
    invalid([](Record &r) { r.path += "/sub"; });
    git.id = "not-a-uuid";
    rejects([&] { history::save(cwd, git); });

    git.accepted.clear();
    git.check = TaskCheck::Inconclusive;
    git.changed = true;
    save(git);
    git.changed = false;
    git.phase = TaskPhase::Failed;
    git.check = TaskCheck::Failed;
    save(git);
    git.phase = TaskPhase::Stopped;
    git.check = TaskCheck::Cancelled;
    save(git);
    Record early = sample();
    early.isolated = true;
    early.phase = TaskPhase::Failed;
    save(early);
    early.phase = TaskPhase::Stopped;
    save(early);
}

void protection(const fs::path &home) {
    const auto cwd = home / "protected";
    fs::create_directory(cwd);
    auto record = history::save(cwd, sample());
    g_autofree char *hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, cwd.c_str(), -1);
    auto root = home / "state/temper/task-results";
    auto dir = root / hash;
    auto file = fs::directory_iterator(dir)->path();
    auto denied = [&] {
        rejects([&] { history::list(cwd); });
        rejects([&] { history::save(cwd, sample()); });
        rejects([&] { history::erase(cwd, record); });
    };
    for (auto path : {root, dir, file}) {
        struct stat st{};
        assert(!lstat(path.c_str(), &st) && !(st.st_mode & 0077));
        assert(!chmod(path.c_str(), st.st_mode | 0040));
        denied();
        assert(!chmod(path.c_str(), st.st_mode));
    }
    int fd = open(dir.c_str(), O_RDONLY | O_DIRECTORY);
    assert(fd >= 0 && !flock(fd, LOCK_EX | LOCK_NB));
    denied();
    close(fd);
    fs::create_hard_link(file, home / "hardlink");
    denied();
    fs::remove(home / "hardlink");
    fs::rename(file, home / "original");
    fs::create_symlink(home / "original", file);
    denied();
    fs::remove(file);
    assert(!mkfifo(file.c_str(), 0600));
    denied();
    fs::remove(file);
    ofstream(file) << "bad\n";
    assert(!chmod(file.c_str(), 0600));
    denied();
    fs::resize_file(file, 2 * 1024 * 1024 + 1);
    denied();
    fs::remove(file);
    fs::rename(home / "original", file);
    fs::rename(root, home / "moved");
    fs::create_directory_symlink(home / "moved", root);
    denied();
    fs::remove(root);
    fs::rename(home / "moved", root);
    assert(history::list(cwd) == vector<Record>{record});

    // A reader holding the old inode still sees the intact prior version.
    ifstream previous(file);
    record.name = "Updated result";
    history::save(cwd, record);
    string data(istreambuf_iterator<char>{previous}, {});
    assert(data.find(record.id) != string::npos && data.find(record.name) == string::npos);
    auto start = data.find('\n') + 1;
    data.replace(start, data.find('\t', start) - start, "253402300799999999");
    ofstream(file) << data;
    rejects([&] { history::save(cwd, sample()); });
    assert(history::list(cwd).size() == 1);
    ofstream(file, ios::app) << "extra\n";
    rejects([&] { history::list(cwd); });
    rejects([&] { history::save(cwd, sample()); });
}

void capacity(const fs::path &home) {
    auto cwd = home / "limit";
    fs::create_directory(cwd);
    for (int i = 0; i < 128; ++i)
        history::save(cwd, sample());
    auto full = history::list(cwd);
    assert(full.size() == 128);
    rejects([&] { history::save(cwd, sample()); });
    assert(history::list(cwd) == full);
    auto latest = history::save(cwd, full.back());
    assert(history::list(cwd).front() == latest);
    history::erase(cwd, latest);
    history::save(cwd, sample());
    assert(history::list(cwd).size() == 128);
}
} // namespace

int main() {
    g_autofree char *tmp = g_dir_make_tmp("temper-results-XXXXXX", nullptr);
    assert(tmp);
    auto home = fs::canonical(tmp);
    assert(g_setenv("HOME", tmp, true) && g_setenv("XDG_STATE_HOME", (home / "state").c_str(), true));
    records(home);
    protection(home);
    capacity(home);
    fs::remove_all(home);
}
