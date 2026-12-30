#include "shells.hpp"
#include "terminal.hpp"

namespace temper {
namespace {
// Capture commands directly from pre-execution hooks. In particular, leave
// the user's leading spaces and embedded newlines intact for history policy.
constexpr auto zsh = R"ZSH(# Source from ~/.zshrc in a Temper session.
if [[ -o interactive && -z ${__temper_zsh_loaded-} ]]; then
    typeset -g __temper_zsh_loaded=1 __temper_fd=${TEMPER_HOOK_FD-}
    unset TEMPER_HOOK_FD
    typeset -gi __temper_busy=0
    __temper_preexec() {
        __temper_busy=1
        if [[ $__temper_fd == 9 ]]; then
            builtin printf 'B\0%s\0%s\0' "$PWD" "$1" >&9
        fi
        builtin printf '\033]133;C\007'
    }
    __temper_precmd() {
        local code=$?
        if (( __temper_busy )); then
            __temper_busy=0
            if [[ $__temper_fd == 9 ]]; then
                builtin printf 'E\0%s\0%s\0' "$PWD" "$code" >&9
            fi
            builtin printf '\033]133;D;%d\007' "$code"
        fi
        builtin printf '\033]133;A\007'
    }
    autoload -Uz add-zsh-hook
    add-zsh-hook preexec __temper_preexec
    add-zsh-hook precmd __temper_precmd
    PS1+="%{"$'\033]133;B\007'"%}"
fi
)ZSH";

constexpr auto fish = R"FISH(# Source from config.fish or pass to fish --init-command.
if status is-interactive; and not set -q __temper_fish_loaded
    set -g __temper_fish_loaded 1
    set -g __temper_fd "$TEMPER_HOOK_FD"
    set -e TEMPER_HOOK_FD
    function __temper_preexec --on-event fish_preexec
        if test "$__temper_fd" = 9
            builtin printf 'B\0%s\0%s\0' "$PWD" "$argv[1]" >&9
        end
        builtin printf '\033]133;C\007'
    end
    function __temper_postexec --on-event fish_postexec
        set -l code $status
        if test "$__temper_fd" = 9
            builtin printf 'E\0%s\0%s\0' "$PWD" "$code" >&9
        end
        builtin printf '\033]133;D;%d\007' "$code"
    end
    function __temper_precmd --on-event fish_prompt
        builtin printf '\033]133;A\007'
    end
end
)FISH";

// PowerShell has no standard preexec hook. Mark Enter on the standard
// PSReadLine handler only, preserving the user's custom keybindings.
constexpr auto pwsh = R"PS(# Dot-source this script from $PROFILE in a Temper session.
if (-not $global:__temper_loaded) {
    $global:__temper_loaded = $true
    $global:__temper_original_prompt = ${function:prompt}
    $global:__temper_busy = $false
    function global:prompt {
        $success = $?
        $saved = $global:LASTEXITCODE
        $code = if ($success) { 0 } elseif ($saved) { $saved } else { 1 }
        $prefix = ''
        if ($global:__temper_busy) {
            $prefix = "$([char]27)]133;D;$code$([char]7)"
            $global:__temper_busy = $false
        }
        $label = if ($global:__temper_original_prompt) {
            & $global:__temper_original_prompt
        } else { "PS $PWD> " }
        $global:LASTEXITCODE = $saved
        return "$prefix$([char]27)]133;A$([char]7)$label$([char]27)]133;B$([char]7)"
    }
    if ((Get-Module PSReadLine) -and
        (Get-PSReadLineKeyHandler -Chord Enter).Function -eq 'AcceptLine') {
        Set-PSReadLineKeyHandler -Chord Enter -ScriptBlock {
            param($key, $arg)
            $line = $null
            $cursor = 0
            [Microsoft.PowerShell.PSConsoleReadLine]::GetBufferState([ref]$line, [ref]$cursor)
            if (-not [string]::IsNullOrWhiteSpace($line)) {
                [Console]::Write("$([char]27)]133;C$([char]7)")
                $global:__temper_busy = $true
            }
            [Microsoft.PowerShell.PSConsoleReadLine]::AcceptLine($key, $arg)
        }
    }
}
)PS";
} // namespace

std::string shell_integration(std::string name) {
    if (name == "bash")
        return bash_integration();
    if (name == "zsh")
        return zsh;
    if (name == "fish")
        return fish;
    if (name == "pwsh" || name == "powershell")
        return pwsh;
    return {};
}
} // namespace temper
