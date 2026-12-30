#!/usr/bin/env bash
# Run under Xvfb. Use a new home to exercise PTY input and restoration
# without touching an existing user's shells, profiles or history.
set -euo pipefail
bin=$(realpath "${1:-build/temper}")
export HOME
HOME=$(mktemp -d)
export XDG_STATE_HOME="$HOME/state" XDG_CONFIG_HOME="$HOME/config" XDG_DATA_HOME="$HOME/data"
export GTK_A11Y=none G_DEBUG=fatal-criticals
unset TEMPER_CONFIG
log="$HOME/gtk.log"
pid=
cleanup() {
    if [[ -n "$pid" ]]; then kill "$pid" 2>/dev/null || true; fi
    if [[ -s "$log" ]]; then cat "$log" >&2; fi
    rm -rf -- "$HOME"
}
trap cleanup EXIT
cd "$HOME"
printf 'PS1="test $ "\n' > .bashrc
mkdir -p "$XDG_CONFIG_HOME/temper"
printf 'show_welcome_on_startup = false\nwallpaper_animation = false\n' > "$XDG_CONFIG_HOME/temper/config.toml"
cat >> "$XDG_CONFIG_HOME/temper/config.toml" <<'TOML'
[keybindings]
swap_panes = "F5"
cycle_pane_focus_forward = "F6"
equalize_panes = "F7"
collapse_all_blocks = "F8"
expand_all_blocks = "F9"
undo_clear_blocks = "F10"
previous_command = "F3"
reinput_selected_commands = "F4"
export_session_json = "F2"
TOML
start() {
    "$bin" "$@" >>"$log" 2>&1 &
    pid=$!
    local wid
    wid=$(timeout 20 xdotool search --all --onlyvisible --sync --pid "$pid" --name 'Temper' | head -1)
    xdotool windowfocus --sync "$wid"
    sleep .6
}
key() { xdotool key --clearmodifiers "$1"; sleep .25; }
command_line() { xdotool type --delay 24 -- "$1"; key Return; }
wait_for() {
    for i in {1..100}; do
        if [[ -f "$2" ]] && grep -qF -- "$1" "$2"; then return; fi
        sleep .1
    done
    echo "Missing $1 in $2" >&2
    exit 1
}
history="$XDG_STATE_HOME/temper/history.jsonl"
state="$XDG_STATE_HOME/temper/windows/1.ini"
start --mode block
command_line 'export TEMPER_PTY_CHECK=preserved'
wait_for 'export TEMPER_PTY_CHECK' "$history"
# Undo restores the original record for explicit navigation and re-entry.
key F8
key F9
key ctrl+shift+k
key F10
key F3
key F4
xdotool type --delay 18 -- ' && echo undo > restored-record'
key Return
wait_for 'undo' restored-record
# Preserve the line break after a full row without adding one after a
# partial row or capturing the shell prompt in a real Block-mode pane.
command_line "printf 'one\\ntwo'"
wait_for 'printf' "$history"
key F2
python3 - "$XDG_DATA_HOME/temper/exports" <<'PYTHON'
import json
import sys
import time
from pathlib import Path

for _ in range(40):
    files = list(Path(sys.argv[1]).glob("session-*.json"))
    if files and files[0].stat().st_size:
        break
    time.sleep(.05)
records = json.loads(files[0].read_text())
assert records[-1]["output"] == "one\ntwo", records[-1]
PYTHON
# Move and extend a selection without entering shell history. Enter on
# multiple cards or Ctrl+Enter on one card must not submit a shell command.
command_line 'echo selected >> card-log'
wait_for selected card-log
key ctrl+Up
key Up
key Down
key shift+Up
key Return
key shift+Down
# Keep Return held past autorepeat, including after releasing Ctrl first.
# Neither the refused chord nor recall may hand a repeated key to the PTY.
xdotool keydown Control_L keydown Return keyup Control_L
sleep 1.2
xdotool keyup Return
sleep .25
xdotool keydown Return
sleep 1.2
xdotool keyup Return
sleep .25
[[ $(wc -l < card-log) -eq 1 ]]
xdotool type --delay 18 -- ' && echo edited > card-edit'
key Return
wait_for edited card-edit
[[ $(wc -l < card-log) -eq 2 ]]
key ctrl+shift+e
command_line 'export SECOND_PANE=second'
wait_for 'export SECOND_PANE' "$history"
key F5
key F7
command_line 'echo "$SECOND_PANE" > moved'
wait_for 'second' moved
key F6
command_line 'echo "$TEMPER_PTY_CHECK" > other'
wait_for 'preserved' other
key F6
key F5
command_line 'false'
wait_for '"exit_code":1' "$history"
key ctrl+shift+x
key ctrl+shift+b
key ctrl+shift+b
key ctrl+shift+d
wait_for '[Node 5]' "$state"
key ctrl+shift+z
wait_for 'zoom=true' "$state"
key ctrl+shift+z
key ctrl+shift+w
key ctrl+shift+1
wait_for 'tabs=2' "$state"
key ctrl+1
command_line 'echo "$TEMPER_PTY_CHECK" > proof'
wait_for 'preserved' proof
key ctrl+shift+w
key ctrl+shift+w
wait "$pid"
pid=
start
command_line 'echo restored > proof'
wait_for 'restored' proof
key ctrl+shift+w
wait "$pid"
pid=
# A preview is transient until the user confirms the theme. Moving the
# pointer aside prevents an accidental hover from changing the preview.
settings="$XDG_CONFIG_HOME/temper/config.toml"
printf 'show_welcome_on_startup = true\nwelcome_theme = "winter"\nwallpaper_animation = false\n' > "$settings"
xdotool mousemove 1 1
start --no-restore
key Right
key Escape
grep -q 'winter' "$settings"
key Right
key Return
wait_for 'christmas' "$settings"
key Escape
command_line 'echo welcome > proof'
wait_for 'welcome' proof
# Wheel motion over the sidebar and terminal must change separate settings.
xdotool mousemove 95 250 keydown ctrl click 4 keyup ctrl
wait_for 'chrome_font_scale = 1.1' "$settings"
grep -q '^font_scale = 1.0' "$settings"
xdotool mousemove 671 410 keydown ctrl click 5 keyup ctrl
wait_for 'font_scale = 0.9' "$settings"
grep -q '^chrome_font_scale = 1.1' "$settings"
key ctrl+shift+w
wait "$pid"
pid=
if command -v vim >/dev/null; then
    printf 'sample text\n' > 'test file'
    start --ide 'test file'
    key i
    xdotool type --delay 35 -- 'edited '
    key Escape
    command_line ':wq'
    wait_for 'edited sample text' 'test file'
    wait "$pid"
    pid=
fi
if grep -E 'CRITICAL|assertion.*failed' "$log"; then exit 1; fi
echo 'GTK window, nested splits, PTY preservation, wallpaper and font scaling passed'
