#!/usr/bin/env bash
# Run only against an explicitly supplied binary and an empty profile.
set -euo pipefail
daemon=$(realpath "${1:?Pass the path to a locally built jcompaniond}")
test_bin=$(realpath build/eva-live)
test -x "$daemon"
home=$(mktemp -d /tmp/temper-eva.XXXXXXXX)
pid=
cleanup() {
    if [[ -n "$pid" ]]; then
        kill "$pid" 2>/dev/null || true
        wait "$pid" 2>/dev/null || true
    fi
    rm -rf -- "$home"
}
trap cleanup EXIT
cd "$home"
private_env=(env -i HOME="$home" XDG_SESSION_ID=temper-fixture XDG_RUNTIME_DIR="$home"
             EVA_COMPANION_SOCKET="$home/eva.sock" LD_LIBRARY_PATH="${LD_LIBRARY_PATH:-}"
             LANG=C.UTF-8 PATH=/usr/bin:/bin)
"${private_env[@]}" "$daemon" "$home/profile" &
pid=$!
for attempt in {1..100}; do
    if [[ -S "$home/eva.sock" ]]; then break; fi
    kill -0 "$pid"
    sleep .05
done
test -S "$home/eva.sock"
"${private_env[@]}" "$test_bin" --isolated-test
