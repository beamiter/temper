#include "review.hpp"
#include <cassert>
#include <json-glib/json-glib.h>
#include <stdexcept>

using namespace temper;
int main() {
    Block a{"ls", "same\nold\n", "/work", 0, 123, 100, 42};
    Block b{"ls", "same\nnew\n", "/work", 2, 150, 22, 44};
    const auto diff = compare_outputs(a, b);
    assert(diff.find("#42") < diff.find("#44"));
    assert(diff.find("- old\n+ new\n") != std::string::npos);
    assert(diff.find("1 unchanged") != std::string::npos);
    b.output_truncated = true;
    assert(compare_outputs(a, b).find("Truncated") != std::string::npos);
    a.output_available = false;
    assert(compare_outputs(a, b).find("unavailable") != std::string::npos);
    b.output.clear();
    b.output_truncated = false;
    b.command = "echo '```'";
    auto md = selected_document({&a, &b}, false);
    assert(md.find("````sh\n") != std::string::npos);
    assert(md.find("unavailable") != std::string::npos);
    auto json = selected_document({&a, &b}, true);
    auto *root = json_from_string(json.c_str(), nullptr);
    assert(root);
    auto *records = json_object_get_array_member(json_node_get_object(root), "records");
    auto *first = json_array_get_object_element(records, 0);
    auto *second = json_array_get_object_element(records, 1);
    assert(json_object_get_int_member(first, "id") == 42);
    assert(!json_object_get_boolean_member(first, "output_available"));
    assert(!json_object_has_member(first, "output"));
    assert(json_object_get_boolean_member(second, "output_available"));
    assert(std::string(json_object_get_string_member(second, "output")).empty());
    json_node_unref(root);
    try {
        selected_document(Selection(65, &a), false);
        assert(false);
    } catch (const std::invalid_argument &) {
    }
    b.output.resize(8 * 1024 * 1024, 'z');
    try {
        selected_document({&b}, true);
        assert(false);
    } catch (const std::length_error &) {
    }
}
