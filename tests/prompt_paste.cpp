#include "prompt_paste.hpp"
#include <cassert>

using namespace temper;
using namespace std::literals;

int main() {
    assert(!clipboard_draft(""));
    assert(clipboard_draft("🧪\t你好") == "🧪\t你好");
    assert(clipboard_draft("one\ntwo") == "one\ntwo");
    assert(clipboard_draft("one\r\ntwo\rthree\n") == "one\ntwo\nthree\n");
    assert(clipboard_draft("\r\nsecond") == "\nsecond");
    assert(clipboard_draft("echo first\r") == "echo first\n");

    assert(!clipboard_draft("one\0two"sv));
    assert(!clipboard_draft("one\x1b[201~\ntwo"));
    assert(!clipboard_draft("\xc2\x9b"
                            "201~"));
    assert(!clipboard_draft("one\u2028two"));
    assert(!clipboard_draft("one\u2029two"));
    assert(!clipboard_draft("one\x7f"));
    assert(!clipboard_draft("a\003b"));
    assert(!clipboard_draft("\xff"));
    std::string large(1024 * 1024, 'a');
    assert(clipboard_draft(large) == large);
    large += 'b';
    assert(!clipboard_draft(large));
}
