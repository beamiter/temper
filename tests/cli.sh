#!/usr/bin/env bash
# Exercise the actual executable without an X server or a user's configuration.
set -euo pipefail
bin=$(realpath "${1:-build/temper}")
tmp=$(mktemp -d "${TMPDIR:-/tmp}/temper-cli.XXXXXXXX")
trap 'rm -rf -- "$tmp"' EXIT
trap 'echo "CLI check failed at line $LINENO" >&2' ERR
export HOME="$tmp/isolated home"
export XDG_CONFIG_HOME="$HOME/config" XDG_STATE_HOME="$HOME/state"
export XDG_DATA_HOME="$HOME/data" XDG_CACHE_HOME="$HOME/cache"
unset DISPLAY WAYLAND_DISPLAY TEMPER_CONFIG BASH_ENV
mkdir -p "$HOME"
cd "$HOME"

expect_status() {
    local expected=$1 actual=0
    shift
    "$bin" "$@" >out 2>err || actual=$?
    if [[ $actual != "$expected" ]]; then
        echo "Expected exit $expected, got $actual for $*" >&2
        cat out err >&2
        return 1
    fi
}

cfg="$XDG_CONFIG_HOME/temper/config.toml"
[[ $("$bin" --config-path) == "$cfg" ]]
[[ $("$bin" --doctor --json) == '{"ok":true,"error":"","shell_available":true,"display_configured":false}' ]]
[[ ! -e "$cfg" ]]
"$bin" --init-config
[[ -s "$cfg" ]]
[[ $("$bin" --check-config "$cfg" --json) == '{"ok":true,"error":""}' ]]
printf '\n# keep this line\n' >>"$cfg"
cp "$cfg" original
expect_status 2 --init-config
cmp original "$cfg"

alt="$HOME/another profile.toml"
printf 'terminal_mode = "chat"\n' >"$alt"
[[ $(TEMPER_CONFIG="$alt" "$bin" --config-path) == "$alt" ]]
[[ $(TEMPER_CONFIG="$alt" "$bin" -c "$cfg" --config-path) == "$cfg" ]]
[[ $("$bin" --config="$alt" --check-config --json) == '{"ok":true,"error":""}' ]]
printf 'terminal_mode = "invalid"\n' >"$alt"
expect_status 1 --check-config "$alt" --json
grep -qF '"ok":false' out
printf 'broken = "private-fixture\n' >"$alt"
expect_status 1 --check-config "$alt" --json
grep -qF '"ok":false' out
if grep -qF private-fixture out err; then
    echo 'Malformed input was disclosed' >&2
    exit 1
fi
expect_status 2 --mode invalid
expect_status 2 --mode
expect_status 2 --unknown-option

for shell in bash fish zsh pwsh; do
    "$bin" --generate-completion "$shell" >"completion.$shell"
    grep -qF 'temper' "completion.$shell"
    "$bin" --completion="$shell" | cmp - "completion.$shell"
done
expect_status 2 --generate-completion unknown
bash -n completion.bash
"$bin" --shell-integration bash >hook.bash
grep -qF PROMPT_COMMAND hook.bash
bash -n hook.bash
echo 'Headless CLI, configuration, completions and Bash hook passed'
