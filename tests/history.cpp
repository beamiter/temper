#include "history.hpp"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <sys/stat.h>

using namespace temper;

static void check(bool result, const char *what) {
    if (!result)
        throw std::runtime_error(what);
}

int main() {
    constexpr int64_t now = 900'000'000;
    Block b{"cargo test --release", "confidential output", "/app/my project", 101, now - 3600000, 123};
    for (auto query :
         {"", "@!ctest", "@!=cargo test", "@cwd:\"my project\" exit:1,101 =cargo test",
          "cmd:\"cargo test\" -cmd:--doc -cwd:/tmp", "目录：“my project” 退出码：1，99-102",
          "状态：失败 目录树：/app -目录树：/app/cache cargo", "dir:\"/app/my project/\"",
          "@within:1h older:59m", "近：24小时 早于：30分钟", "within:7d within:1h =cargo test "}) {
        check(match_history(b, query, now), query);
    }
    for (auto query :
         {"@=Cargo", "status:ok", "exit:101,", "exit:101,400", "exit:101,5-2", "exit:101 exit:101",
          "cmd:\"cargo", "cmd:", "dir:/app", "tree:/ap", "within:59m", "older:1h", "older:0m", "within:-1h",
          "-within:1d", "within:1q", "older:999999999999999d", "cmd:cargo -cmd:test", "=my project"})
        check(!match_history(b, query, now), query);
    check(!match_history(b, "older:2h", 100), "future time");
    check(relative_age(b.end_ms, now) == "1h ago", "age label");
    b.status = 130;
    check(match_history(b, "status:interrupted", now) && !match_history(b, "@!", now), "interrupt");
    check(!safe_history_text("a\nb") && !safe_history_text("a\x1b") && !safe_history_text("\xc0\x80") &&
              !safe_history_text("\u202e") && safe_history_text("echo 中文🙂"),
          "safe recall");

    namespace fs = std::filesystem;
    auto scratch = (fs::temp_directory_path() / "temper-history-XXXXXX").string();
    check(mkdtemp(scratch.data()), "mkdtemp");
    auto path = scratch + "/history.jsonl";
    History h(path);
    auto secret = b;
    secret.private_record = true;
    h.append(secret);
    check(!fs::exists(path), "private records stay in memory");
    h.append(b);
    Block other{"echo \"工作\\\\目录\"", "hidden", "/tmp", 0, now, 1};
    h.append(other);
    b.status = 0;
    h.append(b);
    for (auto command : {"echo a\nb", "export API_KEY=value", " pwd", "curl https://name:pw@host"}) {
        auto sensitive = b;
        sensitive.command = command;
        h.append(sensitive);
    }
    auto rows = h.load();
    check(rows.size() == 2 && rows[0].command == b.command && !rows[0].status &&
              rows[1].command == other.command && rows[1].output.empty(),
          "latest only");
    check(h.load(0).empty() && h.load(1).size() == 1, "bounded read");
    std::ifstream disk(path);
    std::string bytes{std::istreambuf_iterator<char>(disk), {}};
    check(bytes.find("confidential") == std::string::npos && bytes.find("API_KEY") == std::string::npos,
          "secret on disk");
    struct stat st{};
    check(!stat(path.c_str(), &st) && (st.st_mode & 0777) == 0600, "mode");
    std::ofstream(path, std::ios::app) << "corrupt\npartial";
    check(h.load().size() == 2, "damaged record");
    h.append(other);
    check(h.load()[0].command == other.command, "repair tail");
    fs::create_symlink(path, path + ".link");
    History link(path + ".link");
    link.clear();
    check(link.load().empty() && h.load().size() == 2, "symlink protection");
    fs::create_hard_link(path, path + ".hard");
    h.clear();
    check(h.load().empty(), "reject hardlinks");
    fs::remove(path + ".hard");
    check(h.load().size() == 2, "reject hardlink writes");
    h.clear();
    check(h.load().empty(), "clear");
    fs::remove_all(scratch);
    std::cout << "history ok\n";
}
