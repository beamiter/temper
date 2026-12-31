#include "prompt_paste.hpp"
#include "paste_order.hpp"
#include <cassert>

using namespace temper;
using namespace std::literals;

static void ordering() {
    PasteOrder q;
    auto first = q.reserve(1);
    assert(first && q.type(' ') && q.type('A'));
    auto second = q.reserve(2);
    assert(second && q.type('-') && q.type('z'));
    q.submit();
    q.submit();
    assert(q.sealed() && !q.type('a') && !q.reserve(3));
    assert(!q.complete(0, "bad") && !q.complete(99, "bad") && !q.complete(first, ""));
    assert(q.complete(second, "二\n行") && !q.take());
    assert(!q.complete(second, "again"));
    assert(q.complete(first, "一"));
    assert(q.take() == "一");
    assert(q.take() == " A");
    assert(q.take() == "二\n行");
    assert(q.take() == "-z");
    assert(q.empty() && q.sealed() && !q.take());

    PasteOrder other;
    first = other.reserve(100);
    second = other.reserve(200);
    assert(other.complete(first, "a"));
    assert(other.take() == "a" && !other.take() && !other.empty());
    assert(!other.expired(3000199) && other.expired(3000200));
    assert(!other.complete(first, "duplicate"));
    assert(other.complete(second, "b") && other.take() == "b");
    assert(other.empty() && !other.sealed() && !other.expired(9000000));
}

static void limits() {
    PasteOrder reads;
    for (int i = 0; i < 8; ++i)
        assert(reads.reserve(0));
    assert(!reads.reserve(0));
    assert(reads.complete(3, "ready") && reads.reserve(0));
    PasteOrder keys;
    assert(keys.reserve(0));
    for (unsigned key : {0u, 8u, 9u, 13u, 27u, 31u, 127u, 0x4e2du, 0xff0du})
        assert(!keys.type(key));
    for (int i = 0; i < 511; ++i)
        assert(keys.type('~'));
    assert(!keys.type(' ') && !keys.reserve(1));
    PasteOrder bytes;
    std::string chunk(1024 * 1024, 'x');
    auto head = bytes.reserve(0);
    for (int i = 0; i < 4; ++i)
        assert(bytes.complete(bytes.reserve(0), chunk));
    assert(!bytes.type('a') && !bytes.complete(head, "x") && !bytes.take());
}

int main() {
    ordering();
    limits();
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
