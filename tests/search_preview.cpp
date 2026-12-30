#include "search_preview.hpp"
#include <cassert>

using namespace temper;
using Slice = SearchPreview::Slice;
using Scope = SearchPreview::Scope;

static void matched_lines() {
    Block b{"foo", "foo foo\r\nfoo\nfoo\n", "/"};
    Block other{"echo foo", "foo", "/"};
    SearchPreview s({b, other});
    b.output = "replaced";
    assert(s.find("foo", false, true).empty());
    assert(s.hits().size() == 7);
    assert(s.extract(2, Slice::line).text == "foo foo");
    auto matches = s.extract(2, Slice::matches);
    assert(matches.error.empty() && matches.lines == 6);
    assert(matches.text == "foo\nfoo foo\nfoo\nfoo\necho foo\nfoo");
    assert(s.extract(0, Slice::context).text == "foo");
    assert(s.extract(1, Slice::context).text == "foo foo\nfoo\nfoo");
    assert(s.extract(6, Slice::context).text == "foo");
    assert(!s.extract(7, Slice::line).error.empty());
    assert(!s.find("(", true, true).empty());
    assert(!s.extract(0, Slice::matches).error.empty());
}

static void context_lines() {
    Block b{"", "skip\nα\n\n猫猫\nβ\n\nskip", "/"};
    SearchPreview s({b});
    assert(s.find("猫", false, true).empty() && s.hits().size() == 2);
    auto context = s.extract(1, Slice::context);
    assert(context.text == "α\n\n猫猫\nβ\n");
    assert(context.lines == 5 && context.before == 2 && !context.omitted);
    assert(s.find("(?<=猫)猫(?=$)", true, true).empty());
    assert(s.hits().size() == 1 && s.hits()[0].line == 3);
    assert(s.hits()[0].begin == 9 && s.hits()[0].end == 10);
    assert(s.extract(0, Slice::line).text == "猫猫");
    assert(s.find("(?=猫)|猫", true, true).empty() && s.hits().size() == 2);
    assert(s.extract(0, Slice::matches).text == "猫猫");
    assert(!s.find("(?=猫)", true, true).empty() && s.hits().empty());
    assert(!s.extract(0, Slice::context).error.empty());
    assert(!s.find(R"(\C)", true, true).empty() && s.hits().empty());
    assert(!s.find(std::string("a\0b", 3), false, true).empty());
    b.output = "\nx\n\n";
    SearchPreview edges({b});
    assert(edges.find(R"(\bx\b)", true, true).empty());
    context = edges.extract(0, Slice::context);
    assert(context.text == "\nx\n" && context.lines == 3 && context.before == 1);
}

static void incomplete_lines() {
    Block b{"[command too long to report]", "[... truncated ...]\ncut foo\nfoo intact\nlast\n", "/"};
    b.output_truncated = true;
    SearchPreview s({b});
    assert(s.find("foo", false, true).empty());
    assert(!s.extract(0, Slice::line).error.empty());
    assert(!s.extract(0, Slice::context).error.empty());
    assert(!s.extract(1, Slice::matches).error.empty());
    assert(s.extract(1, Slice::line).text == "foo intact");
    auto context = s.extract(1, Slice::context);
    assert(context.text == "foo intact\nlast" && context.omitted && !context.before);
    assert(s.find("truncated", false, true).empty() && !s.extract(0, Slice::line).error.empty());
    assert(s.find("command", false, true).empty() && !s.extract(0, Slice::line).error.empty());
    b.output = "foo\nfoo\nfoo";
    SearchPreview uncertain({b});
    assert(uncertain.find("foo", false, true).empty());
    assert(!uncertain.extract(2, Slice::line).error.empty());
    context = uncertain.extract(1, Slice::context);
    assert(context.text == "foo" && context.omitted && context.lines == 1);
}

static void unsafe_lines() {
    for (std::string bad : {"\033", "\r", "\xff", "\u202e", "\u2060", "\ufffd", ""}) {
        if (bad.empty())
            bad.push_back('\0');
        Block b{"", "foo\tgood\nfoo" + bad + "bad", "/"};
        SearchPreview s({b});
        assert(s.find("foo", false, true).empty());
        assert(s.extract(0, Slice::line).text == "foo\tgood");
        assert(!s.extract(1, Slice::line).error.empty());
        for (auto slice : {Slice::matches, Slice::context}) {
            auto result = s.extract(0, slice);
            assert(!result.error.empty() && result.text.empty());
        }
    }
}

static void copy_limits() {
    Block b{"", "", "/"};
    for (int i = 0; i < 500; ++i)
        b.output += "xx\n";
    SearchPreview at_limit({b});
    assert(at_limit.find("x", false, true).empty());
    assert(at_limit.extract(0, Slice::matches).lines == 500);
    b.output += "x";
    SearchPreview too_many({b});
    assert(too_many.find("x", false, true).empty());
    auto result = too_many.extract(0, Slice::matches);
    assert(!result.error.empty() && result.text.empty());
    assert(too_many.extract(1000, Slice::line).text == "x");

    b.output = "!" + std::string(32767, 'a') + "\n!" + std::string(32766, 'b');
    SearchPreview fits({b});
    assert(fits.find("!", false, true).empty());
    assert(fits.extract(0, Slice::matches).text == b.output);
    assert(fits.extract(1, Slice::context).text == b.output);
    b.output += "c";
    SearchPreview too_large({b});
    assert(too_large.find("!", false, true).empty());
    assert(too_large.extract(0, Slice::line).text.size() == 32768);
    for (auto slice : {Slice::matches, Slice::context}) {
        result = too_large.extract(1, slice);
        assert(!result.error.empty() && result.text.empty());
    }
}

static void order_and_scope() {
    Block a{"X old", "x first\nx second", "/"};
    Block b{"", "x middle", "/"};
    Block c{"x new x", "x one\nx two", "/"};
    SearchPreview s({a, {}, b, c});
    assert(s.find("x", false, false, Scope::all, false, true).empty());
    assert(s.hits().size() == 8);
    assert(s.extract(0, Slice::matches).text == "x new x\nx one\nx two\nx middle\nX old\nx first\nx second");
    assert(s.find("x", false, false, Scope::all, true, true).empty());
    assert(s.hits().size() == 3 && s.hits().front().begin == 0);
    assert(s.extract(0, Slice::matches).text == "x new x\nx middle\nX old");
    assert(s.find("x", false, true, Scope::all, true).empty());
    assert(s.extract(0, Slice::matches).text == "x first\nx middle\nx new x");
    assert(s.find("^x", true, false, Scope::command).empty());
    assert(s.extract(0, Slice::matches).text == "X old\nx new x");
    assert(s.find("x", false, false, Scope::output, true, true).empty());
    assert(s.extract(0, Slice::matches).text == "x one\nx middle\nx first");
    assert(!s.find("middle", false, true, Scope::command).empty() && s.hits().empty());
    assert(s.find("x", false, false).empty() && s.hits().size() == 8);
    assert(s.extract(0, Slice::line).text == "X old");
    assert(s.resolve(0, {a}) == -1);

    a.id = c.id = 7;
    b.id = 20;
    SearchPreview duplicates({a, b, c});
    assert(duplicates.find("x", false, false, Scope::all, true).empty());
    assert(duplicates.extract(0, Slice::matches).text == "X old\nx middle");
    assert(duplicates.resolve(0, {a}) == -1);
    assert(duplicates.find("x", false, false, Scope::all, true, true).empty());
    assert(duplicates.extract(0, Slice::matches).text == "x new x\nx middle");
    assert(duplicates.find("new", false, true, Scope::command, true).empty());
    assert(duplicates.hits().size() == 1);
}

static void filtered_limits() {
    Block command{"x", std::string(65537, 'x'), "/"};
    Block output{std::string(10001, 'x'), "x", "/"};
    SearchPreview a({command});
    assert(a.find("x", false, true, Scope::command).empty());
    assert(a.find("x", false, true, Scope::all, true).empty());
    assert(!a.find("x", false, true).empty() && a.hits().empty());
    SearchPreview b({output});
    assert(b.find("x", false, true, Scope::output).empty());
    assert(b.hits().size() == 1 && b.documents()[b.hits()[0].document].output);
    assert(b.find("x", false, true, Scope::all, true).empty() && b.hits().size() == 1);
    assert(!b.find("x", false, true).empty() && b.hits().empty());
}

static void resolve_live_record() {
    Block b{"cmd", "foo\r\nbar\n", "/"};
    b.id = 42;
    SearchPreview s({b});
    assert(s.resolve(0, {b}) == -1);
    assert(s.find("cmd|bar", true, true).empty());
    assert(s.resolve(0, {b}) == 0 && s.resolve(1, {{}, b}) == 1);
    assert(s.resolve(2, {b}) == -1);
    assert(s.resolve(0, {}) == -1 && s.resolve(0, {b, b}) == -1);
    auto live = b;
    live.id++;
    assert(s.resolve(0, {live}) == -1);
    live = b;
    live.pinned = true;
    assert(s.resolve(0, {live}) == 0 && s.resolve(1, {live}) == 0);
    live.private_record = true;
    assert(s.resolve(0, {live}) == -1 && s.resolve(1, {live}) == -1);
    live = b;
    live.command = "cmd changed";
    assert(s.resolve(0, {live}) == -1 && s.resolve(1, {live}) == 0);
    live = b;
    live.output_available = false;
    assert(s.resolve(0, {live}) == 0 && s.resolve(1, {live}) == -1);
    live = b;
    live.output_truncated = true;
    assert(s.resolve(1, {live}) == -1);
    live = b;
    live.output = "foo\nbar\n";
    assert(s.resolve(1, {live}) == -1);
    live.output = "changed\r\nbar\n";
    assert(s.resolve(1, {live}) == -1);

    b.output = "cut\033bar";
    b.output_truncated = true;
    SearchPreview truncated({b});
    assert(truncated.find("bar", false, true).empty());
    assert(truncated.resolve(0, {b}) == 0);
    assert(!truncated.extract(0, Slice::line).error.empty());
    b.output = truncated.documents().back().text;
    assert(truncated.resolve(0, {b}) == -1);
    b.output = std::string("foo\0bar", 7);
    SearchPreview embedded({b});
    assert(embedded.find("bar", false, true).empty());
    assert(embedded.resolve(0, {b}) == 0);
    b.output.back() = 'x';
    assert(embedded.resolve(0, {b}) == -1);
}

int main() {
    matched_lines();
    context_lines();
    incomplete_lines();
    unsafe_lines();
    copy_limits();
    order_and_scope();
    filtered_limits();
    resolve_live_record();
    Block hidden{"cmd", "match private", "/"};
    hidden.private_record = true;
    SearchPreview mixed({Block{"cmd", "match public", "/"}, hidden});
    assert(mixed.find("match", false, true).empty());
    assert(!mixed.documents()[mixed.hits().front().document].private_record);
    assert(mixed.documents()[mixed.hits().back().document].private_record);
    assert(mixed.extract(0, SearchPreview::Slice::matches).text.empty());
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
