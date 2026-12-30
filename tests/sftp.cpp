#include "sftp.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>

int main() {
    using namespace temper::sftp;
    assert(root_uri("name@host", "2222") == "sftp://name@host:2222/");
    assert(root_uri("name@::1", "") == "sftp://name@[::1]/");
    assert(root_uri("example.com", "") == "sftp://example.com/");
    for (auto bad : {"", "x@-host", "-port", "x@y@z", "user:pw@host", "host/path", "host#other", "host:234",
                     "name with spaces"})
        assert(!root_uri(bad, ""));
    for (auto bad : {"-1", "0", "65536", "22abc", " 2"})
        assert(!root_uri("host", bad));
    assert(valid_path("/") && valid_path("/a b/测试/quotes '#$% ?"));
    for (auto bad : {"relative", "/a/../b", "//", "/./b", "/a/", "/x\n", "/\u202Etest", "/\xff"})
        assert(!valid_path(bad));
    assert(!valid_path(std::string("/a\0b", 4)));

    // Exercise the GIO worker with the local filesystem and no SFTP traffic.
    namespace fs = std::filesystem;
    auto *tmp = g_dir_make_tmp("temper-sftp-test-XXXXXX", nullptr);
    assert(tmp);
    fs::path dir(tmp);
    g_free(tmp);
    const std::string text = "hello\t世界\n";
    std::ofstream(dir / "a #1") << text;
    std::ofstream(dir / "binary").write("a\0b", 3);
    std::ofstream(dir / "control") << "abc\033[123";
    std::ofstream(dir / "too big") << std::string(max_text + 1, 'a');
    std::ofstream(dir / "unsafe\n") << "invalid name";
    fs::create_directory(dir / "z");
    fs::create_symlink("a #1", dir / "alias");
    auto test = [](const fs::path &p, bool preview = true) {
        auto *file = g_file_new_for_path(p.c_str());
        auto result = read(file, preview, nullptr);
        g_object_unref(file);
        return result;
    };
    auto result = test(dir, false);
    assert(result.error.empty() && result.entries.size() == 6 && result.skipped == 1 &&
           result.entries.front().name == "z");
    assert(test(dir / "a #1").text == text);
    for (auto invalid : {"binary", "control", "too big", "alias", "z", "missing"})
        assert(!test(dir / invalid).error.empty());
    fs::remove_all(dir);
}
