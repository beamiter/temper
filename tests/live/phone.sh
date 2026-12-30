#!/usr/bin/env bash
# Run the ignored broker test in the patched JWM test binary. No network,
# pairing, desktop session, saved profile, PTY input or user files required.
set -euo pipefail
broker_test=$(realpath "${1:?Pass the patched jwm-remote unit test binary}")
temper=$(realpath "${2:-build/temper}")
test -x "$broker_test"
test -x "$temper"
home=$(mktemp -d /tmp/temper-phone.XXXXXXXX)
cleanup() { rm -rf -- "$home"; }
trap cleanup EXIT
mkdir -p "$home/config/temper"
cat > "$home/config/temper/config.toml" <<'TOML'
show_welcome_on_startup = false
wallpaper_animation = false
eva_companion_enabled = false
[keybindings]
phone_share = "Ctrl+Alt+P"
TOML
cat > "$home/.bashrc" <<'BASH'
echo OLDEST-MARKER
seq 1 140
echo JWM-VTE-FIXTURE
BASH
cd "$home"
env -i HOME="$home" XDG_RUNTIME_DIR="$home" XDG_CONFIG_HOME="$home/config" \
    XDG_SESSION_ID=temper-fixture JTERM_REMOTE=read GTK_A11Y=none G_DEBUG=fatal-criticals \
    GDK_BACKEND=x11 GSK_RENDERER=cairo LANG=C.UTF-8 PATH="$PATH" SHELL=/bin/bash \
    XDG_DATA_DIRS="${XDG_DATA_DIRS:-/usr/local/share:/usr/share}" LD_LIBRARY_PATH="${LD_LIBRARY_PATH:-}" \
    xvfb-run -a bash -s -- "$broker_test" "$temper" <<'PROBE'
set -euo pipefail
pid=
broker=
cleanup() {
    if [[ -n "$pid" ]]; then kill "$pid" 2>/dev/null || true; wait "$pid" || true; fi
    if [[ -n "$broker" ]]; then kill "$broker" 2>/dev/null || true; wait "$broker" || true; fi
}
trap cleanup EXIT
test_name=phone::terminal::broker::temper_local_desktop_fixture
"$1" "$test_name" --exact --ignored --nocapture > broker.log 2>&1 &
broker=$!
for attempt in {1..100}; do
    if [[ -S "$HOME/jterm-remote-v1/temper.sock" ]]; then break; fi
    kill -0 "$broker" 2>/dev/null || { cat broker.log; exit 1; }
    sleep .05
done
test -S "$HOME/jterm-remote-v1/temper.sock"
"$2" --mode shell --no-restore &
pid=$!
focus() {
    local id
    id=$(timeout 15 xdotool search --onlyvisible --all --sync --pid "$pid" --name "$1" | head -1)
    xdotool windowfocus --sync "$id"
    sleep .3
}
focus Temper
sleep .8
xdotool key --clearmodifiers ctrl+alt+p
focus '^Share this pane'
xdotool key --clearmodifiers alt+h
sleep .2
xdotool key --clearmodifiers alt+s
wait "$broker" || { cat broker.log; exit 1; }
broker=
cat broker.log
grep -q 'Read-only Temper frame verified' broker.log
PROBE
