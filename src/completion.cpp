#include "completion.hpp"
#include <iostream>

namespace temper {
namespace {
// Adapted from beamiter/forge scripts/completions (MIT OR Apache-2.0).
// Temper uses positive numeric window IDs and currently integrates Bash.
constexpr char bash[] = R"COMPLETE(# bash completion for temper

_temper()
{
    local current previous
    current="${COMP_WORDS[COMP_CWORD]}"
    previous="${COMP_WORDS[COMP_CWORD-1]}"

    if [[ "${COMP_WORDS[1]}" == --terminal && COMP_CWORD -gt 1 ]]; then
        mapfile -t COMPREPLY < <(compgen -d -- "${current}")
        compopt -o filenames
        return
    fi

    local formats="--ids --json" child=0 inspect=0 json=0 layouts="" i word
    for (( i=1; i<COMP_CWORD; ++i )); do
        # Readline can retain quotes in COMP_WORDS. Never evaluate them.
        word="${COMP_WORDS[i]//[\"\'\\]/}"
        case "$word" in
            --|-e|--execute) child=1; break ;;
            --inspect-window|--inspect-window=*) inspect=1 ;;
            --json) formats=""; json=1 ;;
            --ids) formats="" ;;
        esac
    done

    # Bash normally splits '=' into a separate word. Some completion
    # frameworks keep --option=value together. Return only the missing part.
    local option="$previous" prefix="" value="$current" id
    if [[ "$current" == --inspect-window=* || "$current" == --restore-window=* || "$current" == --restore-tab=* ]]; then
        option="${current%%=*}"
        prefix="$option="
        value="${current#*=}"
    elif [[ "$previous" == = && COMP_CWORD -ge 3 ]]; then
        option="${COMP_WORDS[COMP_CWORD-2]}"
    elif [[ "$current" == = ]]; then
        value=""
    fi

    if [[ "$option" == --restore-tab ]]; then
        # Tab numbers depend on the inspected layout. Tab completion must
        # never decode a snapshot or offer names from the working directory.
        COMPREPLY=()
        compopt +o default +o bashdefault 2>/dev/null || :
        return
    fi

    if [[ "$option" == --inspect-window || "$option" == --restore-window ]]; then
        COMPREPLY=()
        compopt +o default +o bashdefault 2>/dev/null || :
        compopt -o nosort 2>/dev/null || :
        (( child )) && return
        while IFS= read -r id; do
            if [[ $id =~ ^[1-9][0-9]*$ && $id == "$value"* ]]; then
                COMPREPLY+=("$prefix$id")
            fi
        done < <(command temper --list-windows --ids 2>/dev/null)
        return
    fi

    case "${previous}" in
        -c|--config|--check-config)
            mapfile -t COMPREPLY < <(compgen -f -- "${current}")
            return
            ;;
        -d|--working-directory)
            mapfile -t COMPREPLY < <(compgen -d -- "${current}")
            return
            ;;
        --mode)
            COMPREPLY=($(compgen -W "shell block unified chat vte" -- "${current}"))
            return
            ;;
        --shell-integration)
            mapfile -t COMPREPLY < <(compgen -W bash -- "${current}")
            return
            ;;
        --generate-completion|--completion)
            COMPREPLY=($(compgen -W "bash zsh fish pwsh" -- "${current}"))
            return
            ;;
        -e|--execute)
            COMPREPLY=($(compgen -c -- "${current}"))
            return
            ;;
    esac

    case "${current}" in
        --mode=*)
            local value="${current#*=}"
            COMPREPLY=($(compgen -W "shell block unified chat vte" -- "${value}"))
            COMPREPLY=("${COMPREPLY[@]/#/--mode=}")
            return
            ;;
        --shell-integration=*)
            mapfile -t COMPREPLY < <(compgen -W --shell-integration=bash -- "${current}")
            return
            ;;
        --generate-completion=*|--completion=*)
            local prefix="${current%%=*}="
            local value="${current#*=}"
            COMPREPLY=($(compgen -W "bash zsh fish pwsh" -- "${value}"))
            COMPREPLY=("${COMPREPLY[@]/#/${prefix}}")
            return
            ;;
        --config=*|--check-config=*|--working-directory=*)
            local prefix="${current%%=*}="
            local value="${current#*=}"
            mapfile -t COMPREPLY < <(compgen -f -- "${value}")
            COMPREPLY=("${COMPREPLY[@]/#/${prefix}}")
            return
            ;;
    esac

    if (( inspect && json && !child )); then
        layouts="--layouts"
    fi
    local options="
        -h --help -V --version
        -c --config -d --working-directory -e --execute
        --mode --no-restore --safe-mode --ide --terminal
        --list-windows $formats --inspect-window $layouts --restore-window --restore-tab --doctor --check-config --restore-config-backup
        --config-path --init-config --print-default-config
        --shell-integration --generate-completion --completion
    "
    COMPREPLY=($(compgen -W "${options}" -- "${current}"))
}

complete -o bashdefault -o default -F _temper temper
)COMPLETE";

constexpr char zsh[] = R"COMPLETE(#compdef temper

_temper_window_ids()
{
  local id word
  local -a ids
  for word in "${words[@]}"; do
    case ${(Q)word} in --|-e|--execute) return 1 ;; esac
  done
  for id in "${(@f)$(command temper --list-windows --ids 2>/dev/null)}"; do
    if [[ $id == <1-> ]]; then
      ids+=("$id")
    fi
  done
  (( $#ids )) && compadd -V window-ids -- "${ids[@]}"
}

_temper()
{
  local -a layouts
  if (( ${words[(I)--json]} && ${words[(I)--inspect-window(|=*)]} )); then
    layouts=('--layouts[include anonymous pane trees in JSON]')
  fi
  _arguments -s -S \
    '(-h --help)'{-h,--help}'[show command help]' \
    '(-V --version)'{-V,--version}'[show version]' \
    '(-c --config)'{-c,--config}'[use an alternate config file]:config file:_files' \
    '(-d --working-directory)'{-d,--working-directory}'[start in a directory]:directory:_directories' \
    '(-e --execute)'{-e,--execute}'[run a command instead of the configured shell]:command:_command_names:*::arguments:_normal' \
    '--mode=[override terminal presentation]:backend:(shell block unified chat vte)' \
    '--ide[open the Vim editor for a project directory or file]' \
    '(-)--terminal[start a fresh Shell with Vim in the terminal]' \
    '--no-restore[start a fresh persistable workspace]' \
    '--safe-mode[use isolated VTE defaults without persistence]' \
    '--list-windows[list saved windows by ID]' \
    '--inspect-window=[inspect saved tabs and panes without restoring]:window ID:_temper_window_ids' \
    "${layouts[@]}" \
    '--restore-window=[restore a saved window]:window ID:_temper_window_ids' \
    '--restore-tab=[start on a tab of the restored window]:tab number:_numbers -l 1' \
    '--doctor[run headless environment diagnostics]' \
    '(--json)--ids[print one saved window ID per line with --list-windows]' \
    '(--ids)--json[format diagnostics or saved windows as JSON]' \
    '--check-config=-[validate configuration]:config file:_files' \
    '--restore-config-backup[restore the newest valid config backup]' \
    '--config-path[print the effective config path]' \
    '--init-config[create a config if absent]' \
    '--print-default-config[print the bundled example config]' \
    '--shell-integration=[print shell integration]:shell:(bash)' \
    '--generate-completion=[print command completion]:shell:(bash zsh fish pwsh)' \
    '--completion=[alias for --generate-completion]:shell:(bash zsh fish pwsh)' \
    '*:working directory:_directories'
}

# The generated script may be sourced or autoloaded from fpath.
if [[ $ZSH_EVAL_CONTEXT == *:file ]]; then
  compdef _temper temper
else
  _temper "$@"
fi
)COMPLETE";

constexpr char fish[] = R"COMPLETE(# fish completion for temper

function __temper_window_ids
    for arg in (commandline -opc)
        if contains -- "$arg" -- -e --execute
            return
        end
    end
    command temper --list-windows --ids 2>/dev/null | string match -r '^[1-9][0-9]*$'
end

complete -c temper -s h -l help -d 'Show command help'
complete -c temper -s V -l version -d 'Show version'
complete -c temper -s c -l config -r -F -d 'Use an alternate config file'
complete -c temper -s d -l working-directory -r -a '(__fish_complete_directories)' -d 'Start in a directory'
complete -c temper -s e -l execute -r -a '(__fish_complete_command)' -d 'Run a command instead of the configured shell'
complete -c temper -l mode -r -a 'shell block unified chat vte' -d 'Override terminal presentation'
complete -c temper -l no-restore -d 'Start a fresh persistable workspace'
complete -c temper -l safe-mode -d 'Use isolated VTE defaults without persistence'
complete -c temper -l list-windows -d 'List saved windows by ID'
complete -c temper -l ids -n 'not contains -- --json (commandline -opc)' -d 'Print one saved window ID per line with --list-windows'
complete -c temper -l inspect-window -x -k -a '(__temper_window_ids)' -d 'Inspect saved tabs and panes without restoring'
complete -c temper -l layouts -n 'contains -- --json (commandline -opc); and string match -qr "^--inspect-window(=|\$)" -- (commandline -opc)' -d 'Include anonymous pane trees in JSON'
complete -c temper -l restore-window -x -k -a '(__temper_window_ids)' -d 'Restore a saved window by ID'
complete -c temper -l restore-tab -x -d 'Start on a tab of the restored window (1-based)'
complete -c temper -l doctor -d 'Run headless environment diagnostics'
complete -c temper -l json -n 'not contains -- --ids (commandline -opc)' -d 'Format diagnostics or saved windows as JSON'
complete -c temper -l check-config -F -d 'Validate configuration'
complete -c temper -l restore-config-backup -d 'Restore the newest valid config backup'
complete -c temper -l config-path -d 'Print the effective config path'
complete -c temper -l init-config -d 'Create a config if absent'
complete -c temper -l print-default-config -d 'Print the bundled example config'
complete -c temper -l shell-integration -r -a 'bash' -d 'Print shell integration'
complete -c temper -l generate-completion -r -a 'bash zsh fish pwsh' -d 'Print command completion'
complete -c temper -l completion -r -a 'bash zsh fish pwsh' -d 'Alias for --generate-completion'
complete -c temper -l ide -d 'Open the Vim editor for a project directory or file'
complete -c temper -l terminal -r -a '(__fish_complete_directories)' -d 'Start a fresh Shell with Vim in the terminal'
)COMPLETE";

constexpr char pwsh[] = R"COMPLETE(# PowerShell argument completion for temper

Register-ArgumentCompleter -Native -CommandName temper -ScriptBlock {
    param($wordToComplete, $commandAst, $cursorPosition)

    $start = $cursorPosition - $wordToComplete.Length
    $words = @($commandAst.CommandElements |
        Where-Object { $_.Extent.EndOffset -le $start } |
        ForEach-Object {
            if ($_ -is [System.Management.Automation.Language.StringConstantExpressionAst]) {
                $_.Value
            } else {
                $_.Extent.Text
            }
        })
    $previous = if ($words.Count -ge 2) { $words[-1] } else { '' }
    $child = $words -ccontains '--' -or $words -ccontains '-e' -or $words -ccontains '--execute'

    $prefix = ''
    if ($wordToComplete -cmatch '^(--(?:inspect|restore)-window=)') {
        $prefix = $Matches[1]
    }
    if ($prefix -or $previous -cin '--restore-window', '--inspect-window') {
        if ($child) {
            return
        }
        $exe = Get-Command temper -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($exe) {
            & $exe.Source --list-windows --ids 2>$null |
                Where-Object { $_ -cmatch '^[1-9][0-9]*$' } |
                ForEach-Object {
                    $id = "$prefix$_"
                    if ($id.StartsWith($wordToComplete, [StringComparison]::Ordinal)) {
                        [System.Management.Automation.CompletionResult]::new($id, $id, 'ParameterValue', $id)
                    }
                }
        }
        return
    }

    if ($previous -ceq '--restore-tab' -or $wordToComplete.StartsWith('--restore-tab=')) {
        # No result lets PowerShell replace a typed number with a matching file.
        if (!$child -and $wordToComplete -cmatch '^(?:--restore-tab=)?[0-9]+$') {
            return $wordToComplete
        }
        return
    }
    $values = switch ($previous) {
        '--mode' { @('shell', 'block', 'unified', 'chat', 'vte'); break }
        '--shell-integration' { @('bash'); break }
        '--generate-completion' { @('bash', 'zsh', 'fish', 'pwsh'); break }
        '--completion' { @('bash', 'zsh', 'fish', 'pwsh'); break }
        default {
            @(
                '-h', '--help', '-V', '--version',
                '-c', '--config', '-d', '--working-directory',
                '-e', '--execute', '--mode', '--no-restore', '--safe-mode', '--ide', '--terminal',
                '--list-windows', '--inspect-window', '--restore-window', '--restore-tab', '--doctor', '--check-config'
                if ($words -cnotcontains '--json' -and $words -cnotcontains '--ids') { '--ids', '--json' }
                if (!$child -and $words -ccontains '--json' -and ($words -cmatch '^--inspect-window(=|$)')) { '--layouts' }
                '--restore-config-backup', '--config-path', '--init-config',
                '--print-default-config', '--shell-integration',
                '--generate-completion', '--completion'
            )
        }
    }

    $values |
        Where-Object { $_ -like "$wordToComplete*" } |
        ForEach-Object {
            [System.Management.Automation.CompletionResult]::new(
                $_, $_, 'ParameterValue', $_
            )
        }
}
)COMPLETE";

} // namespace

int generate_completion(std::string name) {
    if (name == "bash")
        std::cout << bash;
    else if (name == "zsh")
        std::cout << zsh;
    else if (name == "fish")
        std::cout << fish;
    else if (name == "pwsh" || name == "powershell")
        std::cout << pwsh;
    else {
        std::cerr << "temper: expected bash, zsh, fish or pwsh for completion\n";
        return 2;
    }
    return std::cout ? 0 : 1;
}
} // namespace temper
