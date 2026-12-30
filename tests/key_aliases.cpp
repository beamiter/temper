#include "key_aliases.hpp"
#include <cassert>
#include <set>

int main() {
    using temper::aliases_for;
    std::set<std::string> seen;
    auto check = [&](const std::string &id, const std::string &alias) {
        auto keys = aliases_for(id);
        assert(keys.size() == 1 && keys.front() == alias);
        assert(seen.insert(alias).second);
        assert(aliases_for(alias).empty()); // No reverse or chained fallback.
    };
    check("open_agent", "open_shell_agent");
    check("compare_selected_outputs", "compare_command_output");
    check("collapse_selected_blocks", "block:collapse_selected");
    check("expand_selected_blocks", "block:expand_selected");
    check("toggle_command_palette", "open_palette");
    check("open_history_palette", "history_palette");
    check("open_workflows", "workflows_palette");
    check("toggle_ai_panel", "open_ai_panel");
    check("quick_select", "edit:quick_select");
    check("remote_desktop", "show_remote_desktop");
    for (std::string provider : {"codex", "agy"}) {
        check("open_" + provider + "_cli", "agent:launch:" + provider);
        check("resume_" + provider + "_cli", "agent:resume:" + provider);
    }

    // A pane close cannot stand in for a whole tab close. A detached tmux
    // session has different ownership from a provider's conversation history.
    for (auto id : {"close_pane_or_tab", "open_managed_sessions", "open_codex_sessions", "show_remote_picker",
                    "show_eva", "open_claude_cli", "open_codex_cli ", "OPEN_CODEX_CLI", "", "unknown"})
        assert(aliases_for(id).empty());
}
