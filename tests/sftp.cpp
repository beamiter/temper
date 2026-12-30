#include "sftp.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <sys/stat.h>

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

    // A local GIO backend can parse SFTP URIs without contacting a host.
    // Check the actual chain, including the advancing step in optimized builds.
    g_setenv("GIO_USE_VFS", "local", true);
    {
        g_autoptr(GFile) leaf = g_file_new_for_uri("sftp://example.invalid/a/b/file");
        g_autoptr(GFile) root = g_file_new_for_uri("sftp://example.invalid/");
        std::vector<std::string> seen;
        auto inspect = [&](GFile *parent) {
            g_autofree char *uri = g_file_get_uri(parent);
            seen.emplace_back(uri);
            return true;
        };
        assert(check_remote_parents(leaf, inspect));
        assert((seen == std::vector<std::string>{"sftp://example.invalid/", "sftp://example.invalid/a",
                                                 "sftp://example.invalid/a/b"}));
        int checks = 0;
        assert(!check_remote_parents(leaf, [&](GFile *) { return ++checks < 2; }));
        assert(checks == 2);
        seen.clear();
        assert(!check_remote_parents(root, inspect) && seen.empty());
        std::string deep = "sftp://example.invalid";
        for (int i = 0; i < 65; ++i)
            deep += "/dir";
        g_autoptr(GFile) nested = g_file_new_for_uri(deep.c_str());
        assert(!check_remote_parents(nested, inspect) && seen.empty());
    }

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

    // Both endpoints are temporary local GFiles, exercising the same bounded
    // GIO read and exclusive-create path without mounting or contacting a host.
    auto copy_one = [](const fs::path &from, const fs::path &to, GCancellable *stop = nullptr) {
        g_autoptr(GFile) source = g_file_new_for_path(from.c_str());
        g_autoptr(GFile) destination = g_file_new_for_path(to.c_str());
        return transfer(source, destination, stop);
    };
    auto contents = [](const fs::path &path) {
        std::ifstream input(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(input), {});
    };
    auto other = dir / "z";
    auto uploaded = other / "a #1";
    auto delivered = copy_one(dir / "a #1", uploaded);
    assert(delivered.error.empty() && delivered.bytes == text.size() && contents(uploaded) == text);
    auto public_bits = fs::perms::group_all | fs::perms::others_all;
    assert((fs::status(uploaded).permissions() & public_bits) == fs::perms::none);
    assert(!copy_one(dir / "binary", uploaded).error.empty() && contents(uploaded) == text);
    assert(!copy_one(uploaded, uploaded).error.empty() && contents(uploaded) == text);

    auto binary = other / "二进制 # % '?";
    std::ofstream(binary).write("\0abc\xff", 5);
    auto downloaded = dir / binary.filename();
    auto got = copy_one(binary, downloaded);
    assert(got.error.empty() && got.bytes == 5 && contents(downloaded) == contents(binary));
    std::ofstream(dir / "empty").close();
    auto empty = copy_one(dir / "empty", other / "empty");
    assert(empty.error.empty() && !empty.bytes && fs::file_size(other / "empty") == 0);

    fs::create_directory_symlink("z", dir / "linkdir");
    fs::create_symlink("absent", dir / "dangling");
    assert(!mkfifo((dir / "pipe").c_str(), 0600));
    for (auto name : {"alias", "linkdir/a #1", "dangling", "pipe", "z", "unsafe\n", "missing"}) {
        assert(!copy_one(dir / name, other / "rejected").error.empty());
        assert(!fs::exists(other / "rejected"));
    }
    for (auto name : {"alias", "linkdir/rejected", "dangling", "pipe", "z", "new\n", "missing/file"})
        assert(!copy_one(dir / "binary", dir / name).error.empty());
    assert(fs::is_symlink(dir / "alias") && contents(dir / "a #1") == text);
    assert(fs::is_symlink(dir / "dangling") && !fs::exists(dir / "absent"));
    assert(fs::is_fifo(dir / "pipe") && !fs::exists(other / "rejected"));
    assert(!fs::exists(dir / "new\n") && !fs::exists(dir / "missing"));

    g_autoptr(GCancellable) stop = g_cancellable_new();
    g_cancellable_cancel(stop);
    assert(copy_one(binary, other / "cancelled", stop).error.find("cancel") != std::string::npos);
    assert(!fs::exists(other / "cancelled"));
    fs::resize_file(dir / "empty", max_transfer + 1);
    assert(!copy_one(dir / "empty", other / "limit").error.empty());
    assert(!fs::exists(other / "limit"));
    fs::resize_file(dir / "empty", max_transfer);
    auto largest = copy_one(dir / "empty", other / "limit");
    assert(largest.error.empty() && largest.bytes == max_transfer &&
           fs::file_size(other / "limit") == max_transfer);
    fs::remove_all(dir);
}
