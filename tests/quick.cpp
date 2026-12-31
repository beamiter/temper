#include "quick.hpp"
#include <cassert>
using namespace temper;
int main() {
    auto items = scan_items("src/main.rs:8:2:println src/main.rs:9 src/main.rs:9 "
                            "https://example.com:443/build#L4 127.0.0.1:3000 abcdef123 "
                            "12345678-abcd-abcd-abcd-abcdef123456\nFile \"/home/dev/my file.py\", line 14\n");
    assert(copy_items(scan_items("src/literal.rs:123:45"), "location") == "src/literal.rs:123:45");
    assert(scan_items("src/literal.rs:012:5").at(0).literal_suffix == ":012:5");
    assert(scan_items("\"./two words.cpp\":3").at(0).literal_suffix.empty());
    assert(scan_items("\"./two words.cpp:3\"").at(0).literal_suffix == ":3");
    assert(scan_items("File \"./test.py\", line 4").at(0).literal_suffix.empty());
    assert(items.size() == 7);
    assert(copy_items(filter_items(items, "ext:rs"), "path") == "src/main.rs");
    assert(copy_items(filter_items(items, "ext:rs line:6-8"), "json") == "[\"src/main.rs:8:2\"]");
    assert(copy_items(filter_items(items, "has:port port:443"), "host") == "example.com");
    assert(copy_items(filter_items(items, "path:src/* repeated:path unique:path"), "value") ==
           "src/main.rs:8:2");
    assert(copy_items(filter_items(items, "类型：路径 行号：14"), "location") ==
           "\"/home/dev/my file.py:14\"");
    assert(copy_items(filter_items(items, "type:hash,uuid rows:1"), "value") == "abcdef123");
    assert(filter_items(items, "line:9-1").empty());
    assert(filter_items(items, "type:unknown").empty());
    assert(filter_items(items, "mnrs").size() == 2);
    assert(copy_items(scan_items("sandbox:/mnt/test.cpp host:/path/to/data"), "path").empty());
}
