#include "key_aliases.hpp"
#include <string_view>

namespace temper {
std::vector<std::string> aliases_for(const std::string &id) {
    // Forge and Anvil src/keybindings.rs (config_key and from_config_key).
    // Restrict this list to actual IDs. Palette search phrases, arguments
    // and provider names alone must never be interpreted as launch actions.
    static constexpr struct {
        std::string_view local, imported;
    } names[] = {
        {"open_agent", "open_shell_agent"},
        {"compare_selected_outputs", "compare_command_output"},
        {"collapse_selected_blocks", "block:collapse_selected"},
        {"expand_selected_blocks", "block:expand_selected"},
        {"toggle_command_palette", "open_palette"},
        {"open_history_palette", "history_palette"},
        {"open_workflows", "workflows_palette"},
        {"quick_select", "edit:quick_select"},
        {"remote_desktop", "show_remote_desktop"},
        // Temper opens a modal in one direction. Keep open_ai_panel a
        // separate action if toggle_ai_panel ever gains a close operation.
        {"toggle_ai_panel", "open_ai_panel"},
        {"open_codex_cli", "agent:launch:codex"},
        {"resume_codex_cli", "agent:resume:codex"},
        {"open_agy_cli", "agent:launch:agy"},
        {"resume_agy_cli", "agent:resume:agy"},
    };
    std::vector<std::string> result;
    for (auto [local, imported] : names)
        if (local == id)
            result.emplace_back(imported);
    return result;
}
} // namespace temper
