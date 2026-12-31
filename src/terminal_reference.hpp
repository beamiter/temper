#pragma once
#include <optional>
#include <string>
#include <string_view>

namespace temper {
// Keep a quoted span (even an invalid one) in one VTE match. Otherwise a click
// on the last word can resolve to an unrelated file in the working directory.
inline constexpr char terminal_reference_pattern[] =
    R"re((?:"[^"\r\n]*+(?:"|$)|'[^'\r\n]*+(?:'|$)|`[^`\r\n]*+(?:`|$)|“[^”\r\n]*+(?:”|$)|「[^」\r\n]*+(?:」|$)))re"
    R"re((?:, line [0-9]+|[^\s<>"'`“”「」()\[\]{},;]*+))re"
    R"re(|(?<![^\s<>()\[\]{}])(?=[\pL\pN_~+-]*[./]|(?:README|LICENSE|Makefile|Dockerfile)\b))re"
    R"re([\pL\pN_~+./#:-]++(?=$|[\s<>()\[\]{},;]))re";

struct TerminalReference {
    std::string path, suffix;
    int line = 0, column = 0, last = 0;
    // A position after closing quotes is not part of the literal filename.
    bool outside_quotes = false;
};
std::optional<TerminalReference> terminal_reference(std::string_view hit);
} // namespace temper
