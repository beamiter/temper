#!/usr/bin/env python3
"""Use a private X11 clipboard and Bash to check asynchronous multiline paste.
xvfb-run -a python3 -B tests/live/paste.py build/temper [--order] [--mode block] [--screenshots DIR]
"""
import argparse
import os
from pathlib import Path
import subprocess as sp
import tempfile
import time
import tkinter as tk


PAYLOAD = "echo ONE\necho TWO"
BASHRC = r"""
unset HISTFILE
PS1='test $ '
PROMPT_COMMAND='printf x >> "$HOME/prompts"'
capture() { printf '%s\n' "$READLINE_LINE" > "$HOME/draft"; READLINE_LINE=; READLINE_POINT=0; }
bind -x '"\C-g":capture'
trap 'case "$BASH_COMMAND" in "echo ONE"|"echo TWO") printf "%s\n" "$BASH_COMMAND" >> "$HOME/ran";; esac' DEBUG
"""


def xdo(*args):
    return sp.check_output(["xdotool", *map(str, args)], timeout=12, text=True).strip()


def exercise(proc, reader, home, label, bracketed, screenshots, order, override):
    def pump(seconds, until=lambda: False):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            assert proc.poll() is None, f"{label} exited {proc.returncode}"
            reader.update()
            if until():
                return True
            time.sleep(.025)
        return False

    win = xdo("search", "--sync", "--onlyvisible", "--all", "--pid", proc.pid, "--name", "Temper").splitlines()[0]
    xdo("windowfocus", "--sync", win)
    prompts, draft, log = home / "prompts", home / "draft", home / "ran"
    assert pump(6, prompts.is_file), f"{label} Bash did not start"
    pump(.35)
    assert prompts.read_bytes() == b"x", "Unexpected startup prompt count"

    def state():
        return prompts.stat().st_size, log.read_text().splitlines() if log.exists() else []

    def trial(action, text, expected, *, keys=(), second=None, submit=(), blur=False, delay=.18,
              first="ctrl+shift+v", blocked=False):
        name = f"{label}-{action}"
        before = state()
        offered = []
        replies = [text] if second is None else [text, second]

        def provide(offset, length):
            # Hold the first actual X selection reply until all the keys have
            # been delivered. Each small payload fits in a single transfer.
            if not offered and keys:
                xdo("key", "--delay", 25, *keys)
                if blur:
                    xdo("windowfocus", "--sync", reader.winfo_id())
                time.sleep(delay)
            if int(offset) == 0:
                offered.append(state())
            # A cancelled GDK read may retry the selection. Keep the last
            # offered bytes stable and check delivery at the actual prompt.
            reply = replies[min(len(offered), len(replies)) - 1]
            return reply[int(offset):int(offset) + int(length)]

        # VTE's native Shift+Insert reads PRIMARY. It must not bypass the
        # ordered CLIPBOARD queue, even when Paste is disabled or rebound.
        reader.selection_handle(lambda *_: "PRIMARY", selection="PRIMARY", type="UTF8_STRING")
        reader.selection_own(selection="PRIMARY")
        reader.selection_handle(provide, selection="CLIPBOARD", type="UTF8_STRING")
        reader.selection_own(selection="CLIPBOARD")
        reader.update()
        xdo("key", "--clearmodifiers", first)
        if not blocked:
            assert pump(5, lambda: len(offered) >= len(replies)), f"{name} missing clipboard read"
        if submit:
            pump(3, lambda: state() != before)
        pump(.45)
        if blur:
            assert xdo("getwindowfocus") != win, "Focus did not leave Temper"
            xdo("windowfocus", "--sync", win)
            pump(.2)
        if screenshots:
            sp.run(["import", "-window", win, screenshots / (name + ".png")], check=True, timeout=12)
        xdo("key", "--clearmodifiers", "ctrl+g")
        assert pump(4, lambda: draft.exists() and draft.stat().st_size), f"{name} Bash not editable"
        actual = draft.read_text().removesuffix("\n")
        draft.unlink()
        assert not blocked or not offered, f"{name} read clipboard despite override"
        assert all(s == before for s in offered), f"{name} premature execution: {offered}"
        assert actual == expected, f"{name} expected draft {expected!r}, got {actual!r}"
        wanted = (before[0] + 1, before[1] + list(submit)) if submit else before
        assert state() == wanted, f"{name} expected prompts/commands {wanted}, got {state()}"
        print(f"PASS {name} draft={actual!r} prompts={wanted[0]}", flush=True)

    if order:
        paste = "ctrl+shift+v"
        alternate = "shift+Insert"
        if override:
            trial("unbound", "echo ONE", "", first=alternate, blocked=True)
            if override == "rebound":
                trial("custom", "echo ONE", "", first="F6", keys=("Return",), submit=("echo ONE",))
            return
        trial("insert", PAYLOAD, "" if bracketed else "echo ONE", first=alternate,
              keys=("Return",), submit=PAYLOAD.splitlines() if bracketed else ())
        trial("mixed", "echo ", "echo ONE!", first=paste, second="ONE", keys=(alternate, "exclam"))
        trial("two-pastes", "echo ", "echo ONE aB-2", second="ONE",
              keys=(paste, "space", "a", "shift+b", "minus", "2"))
        trial("interleaved", "echo", "", second="ON", submit=("echo ONE",),
              keys=("space", paste, "shift+e", "Return", "Return"))
        trial("empty-read", "", "", keys=("e", "c", "h", "o", "Return"))
        trial("edit-after-return", "echo ONE", "", keys=("Return", "x"))
        trial("focus-loss", "echo ONE", "", keys=("space", "x", "Return"), blur=True)
        if not bracketed:
            trial("partial-second", "echo ", "echo ONE", second="ONE\necho TWO",
                  keys=(paste, "space", "x", "Return"))
        if label == "block-on":
            trial("late-read", "echo ONE", "", keys=("space", "x", "Return"), delay=3.4)
        return

    trial("plain", PAYLOAD, PAYLOAD if bracketed else "echo ONE")
    trial("queued", PAYLOAD, "" if bracketed else "echo ONE", keys=("Return",),
          submit=PAYLOAD.splitlines() if bracketed else ())
    if bracketed:
        trial("blur", PAYLOAD, "", keys=("Return",), blur=True)
    else:
        trial("empty", "\necho TWO", "", keys=("Return",))


def run(binary, reader, tmp, mode, bracketed, screenshots, order, override=""):
    setting = "on" if bracketed else "off"
    label = mode + "-" + (override or setting)
    home = Path(tmp) / label
    cfg = home / "config/temper"
    cfg.mkdir(parents=True)
    (home / "runtime").mkdir(mode=0o700)
    bindings = {"": "", "disabled": "[keybindings]\npaste=false\n", "rebound": '[keybindings]\npaste="F6"\n'}
    (cfg / "config.toml").write_text(
        'shell="/bin/bash"\nshow_welcome_on_startup=false\nworkspace_wallpaper=false\n'
        'wallpaper_animation=false\ncommand_history_enabled=false\neva_companion_enabled=false\nai_enabled=false\n'
        + bindings[override])
    (home / ".bashrc").write_text(f"bind 'set enable-bracketed-paste {setting}'\n" + BASHRC)
    env = dict(os.environ, HOME=str(home), PWD=str(home), SHELL="/bin/bash",
               XDG_RUNTIME_DIR=str(home / "runtime"), XDG_CONFIG_HOME=str(home / "config"),
               XDG_STATE_HOME=str(home / "state"), XDG_DATA_HOME=str(home / "data"),
               XDG_CACHE_HOME=str(home / "cache"))
    proc = sp.Popen([binary, "--mode", mode, "--no-restore"], cwd=home, env=env)
    try:
        exercise(proc, reader, home, label, bracketed, screenshots, order, override)
    finally:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=4)
            except sp.TimeoutExpired:
                proc.kill()
                proc.wait()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--mode", choices=("block", "unified"))
    parser.add_argument("--order", action="store_true", help="test delayed reads interleaved with typing")
    parser.add_argument("--screenshots", type=Path)
    args = parser.parse_args()
    if not __debug__ or "xvfb-run." not in os.environ.get("XAUTHORITY", ""):
        parser.error("Run under xvfb-run -a with assertions enabled")
    binary = args.binary.resolve(strict=True)
    if args.screenshots:
        args.screenshots.mkdir(mode=0o700, parents=True, exist_ok=True)
    keep = ("DISPLAY", "XAUTHORITY", "PATH", "LD_LIBRARY_PATH", "XDG_DATA_DIRS")
    env = {k: os.environ[k] for k in keep if k in os.environ}
    os.environ.clear()
    os.environ.update(env, LC_ALL="C.UTF-8", GTK_A11Y="none", GDK_BACKEND="x11", GSK_RENDERER="cairo",
                      GSETTINGS_BACKEND="memory", MAGICK_THREAD_LIMIT="1")
    with tempfile.TemporaryDirectory(prefix="temper-paste-") as tmp:
        os.environ["HOME"] = tmp
        reader = tk.Tk()
        reader.geometry("2x2+0+0")
        reader.update()
        try:
            for mode in ([args.mode] if args.mode else ["block", "unified"]):
                for bracketed in (True, False):
                    run(binary, reader, tmp, mode, bracketed, args.screenshots, args.order)
            if args.order:
                for override in ("disabled", "rebound"):
                    run(binary, reader, tmp, args.mode or "block", True, args.screenshots, True, override)
        finally:
            reader.destroy()
