#include "search_preview.hpp"
#include <cassert>

using namespace temper;

int main() {
    Block b{"printf", "猫🙂猫猫\n猫のcat CAT", "/"};
    b.id = 7;
    b.output_truncated = true;
    Block missing{"other command", "redacted", "/"};
    missing.output_available = false;
    SearchPreview s({b, missing});
    b.output = "changed";
    assert(s.find("猫", false, true).empty());
    assert(s.hits().size() == 4);
    int positions[] = {0, 2, 3, 5};
    for (size_t i = 0; i < 4; ++i) {
        const auto &hit = s.hits()[i];
        assert(hit.begin == positions[i] && hit.end == hit.begin + 1);
        auto &doc = s.documents()[hit.document];
        assert(doc.id == 7 && doc.output && doc.truncated);
    }
    assert(s.missing() == 1);
    assert(!s.find("redacted", false, false).empty());
    assert(s.find("cat", false, false).empty() && s.hits().size() == 2);
    assert(s.find("cat", false, true).empty() && s.hits().size() == 1);
    assert(s.find("猫.猫", true, false).empty() && s.hits().size() == 1);
    assert(!s.find("猫\\s猫", true, false).empty());
    assert(!s.find("(", true, false).empty());
    assert(!s.find("a*", true, false).empty());
    assert(s.hits().empty());
    assert(!s.find("changed", false, false).empty());
    assert(s.find("printf", false, false).empty());
    assert(!s.documents()[s.hits()[0].document].output);
    b.output = std::string(10001, 'b');
    SearchPreview too_many({b});
    assert(!too_many.find("b", false, false).empty() && too_many.hits().empty());
    b.output = std::string(1024 * 1024, 'a');
    SearchPreview oversized({b});
    assert(!oversized.find("a", false, false).empty() && oversized.documents().empty());
}
