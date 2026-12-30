#include "phone.hpp"
#include "phone_guard.hpp"

#include <cassert>

using namespace temper;
using namespace std;

int main() {
    for (auto sgr : {"\033[8m"s, "\033[0;8m"s, "\033[08;32m"s, "\033[0;0\b8m"s,
                     "\xc2\x9b"
                     "8m"s}) {
        for (size_t i = 0; i <= sgr.size(); ++i) {
            PhoneGuard guard;
            guard.inspect("visible");
            assert(guard.safe());
            guard.inspect(sgr.substr(0, i));
            guard.inspect(sgr.substr(i));
            guard.inspect("hidden\033[0m");
            assert(!guard.safe());
        }
    }
    PhoneGuard guard;
    guard.inspect("\033[1;35m中文\033[0m\033[?104");
    guard.inspect("9h");
    assert(guard.in_alternate() && guard.safe());
    guard.inspect("\033[?1049l");
    assert(!guard.in_alternate() && guard.safe());
    guard.inspect("\033[?47;25h");
    assert(guard.in_alternate());
    guard.inspect("\033c");
    assert(!guard.in_alternate());

    g_autoptr(JsonObject) input = json_object_new();
    assert(!phone_input(input));
    json_object_set_string_member(input, "kind", "text");
    json_object_set_string_member(input, "text", "中文测试");
    assert(!phone_input(input));
    json_object_set_boolean_member(input, "submit", false);
    assert(phone_input(input) == "中文测试");
    json_object_set_boolean_member(input, "submit", true);
    assert(phone_input(input) == "中文测试\r");
    json_object_set_string_member(input, "text", string(4000, 'x').c_str());
    assert(phone_input(input)->size() == 4001);
    for (auto value : {""s, "hidden\nsecond"s, "tab\t"s, "\033[A"s, "\u202eabc"s, "\u2066"s, "\u061c"s,
                       "\u2028"s, string(4001, 'y')}) {
        json_object_set_string_member(input, "text", value.c_str());
        assert(!phone_input(input));
    }
    json_object_set_string_member(input, "kind", "key");
    json_object_set_string_member(input, "key", "up");
    assert(!phone_input(input));
    json_object_remove_member(input, "submit");
    json_object_remove_member(input, "text");
    assert(phone_input(input) == "\033[A");
    json_object_set_string_member(input, "key", "ctrl_c");
    assert(phone_input(input) == "\003");
    json_object_set_string_member(input, "key", "unknown");
    assert(!phone_input(input));
}
