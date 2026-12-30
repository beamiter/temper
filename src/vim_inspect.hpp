#pragma once
#include "vim_picker.hpp"

namespace temper::vim {
enum class InspectKind { None, Issues, Errors, Warnings, Symbols, Tests, Git };

struct Inspection {
    InspectKind kind = InspectKind::None;
    Source source = Source::None;
    std::string filter{};
    const char *name = "";
};

// Pass the complete Quick open input. Only a leading '[' starts an inspection.
Inspection inspect_query(std::string_view text);
// Return original indices so Vim handles and Git hunks stay attached to their rows.
std::vector<size_t> inspect_matches(const Choices &choices, const std::string &root, const Inspection &query);
} // namespace temper::vim
