#pragma once
#include <string>
#include <string_view>
#include <vector>

namespace temper::local::markdown {
enum class Kind { Paragraph, Heading, Rule, Quote, Bullet, Ordered, Task, Code, Table };
struct Block {
    Kind kind = Kind::Paragraph;
    int first = 1, last = 1; // inclusive source line numbers
    int level = 0;           // heading depth
    bool checked = false;
    std::string text, info;                     // code text + language, list text + ordinal marker
    std::vector<std::vector<std::string>> rows; // first row holds table headings
};
using Blocks = std::vector<Block>;
enum class Style { Plain, Bold, Italic, Code, Strike };
struct Run {
    Style style;
    std::string text;
};
bool supported(std::string_view path);
Blocks parse(std::string_view source);
std::vector<Run> runs(std::string_view text);
} // namespace temper::local::markdown
