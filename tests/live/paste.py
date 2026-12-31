#!/usr/bin/env python3
"""Use a private X11 clipboard and Bash to check asynchronous multiline paste.
xvfb-run -a python3 -B tests/live/paste.py build/temper [--mode block] [--screenshots DIR]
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


def exercise(proc, reader, home, label, bracketed, screenshots):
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

    def trial(action, text, expected, submit=False):
        name = f"{label}-{action}"
        before = state()
        offered = []

        def provide(offset, length):
            # Hold the actual X selection reply while we send Enter or move focus.
            if not offered:
                if action != "plain":
                    xdo("key", "Return")
                    if action == "blur":
                        xdo("windowfocus", "--sync", reader.winfo_id())
                    time.sleep(.18)
                offered.append(state())
            return text[int(offset):int(offset) + int(length)]

        reader.selection_handle(provide, selection="CLIPBOARD", type="UTF8_STRING")
        reader.selection_own(selection="CLIPBOARD")
        reader.update()
        xdo("key", "--clearmodifiers", "ctrl+shift+v")
        assert pump(5, lambda: offered), f"{name} no clipboard read"
        if submit:
            pump(3, lambda: state() != before)
        pump(.45)
        if action == "blur":
            assert xdo("getwindowfocus") != win, "Focus did not leave Temper"
            xdo("windowfocus", "--sync", win)
            pump(.2)
        if screenshots:
            sp.run(["import", "-window", win, screenshots / (name + ".png")], check=True, timeout=12)
        xdo("key", "--clearmodifiers", "ctrl+g")
        assert pump(4, lambda: draft.exists() and draft.stat().st_size), f"{name} Bash not editable"
        actual = draft.read_text().removesuffix("\n")
        draft.unlink()
        assert offered == [before], f"{name} Return reached Bash before clipboard delivery"
        assert actual == expected, f"{name} expected draft {expected!r}, got {actual!r}"
        wanted = (before[0] + 1, before[1] + PAYLOAD.splitlines()) if submit else before
        assert state() == wanted, f"{name} expected prompts/commands {wanted}, got {state()}"
        print(f"PASS {name} draft={actual!r} prompts={wanted[0]}", flush=True)

    trial("plain", PAYLOAD, PAYLOAD if bracketed else "echo ONE")
    trial("queued", PAYLOAD, "" if bracketed else "echo ONE", submit=bracketed)
    if bracketed:
        trial("blur", PAYLOAD, "")
    else:
        trial("empty", "\necho TWO", "")


def run(binary, reader, tmp, mode, bracketed, screenshots):
    setting = "on" if bracketed else "off"
    label = mode + "-" + setting
    home = Path(tmp) / label
    cfg = home / "config/temper"
    cfg.mkdir(parents=True)
    (home / "runtime").mkdir(mode=0o700)
    (cfg / "config.toml").write_text(
        'shell="/bin/bash"\nshow_welcome_on_startup=false\nworkspace_wallpaper=false\n'
        'wallpaper_animation=false\ncommand_history_enabled=false\neva_companion_enabled=false\nai_enabled=false\n')
    (home / ".bashrc").write_text(f"bind 'set enable-bracketed-paste {setting}'\n" + BASHRC)
    env = dict(os.environ, HOME=str(home), PWD=str(home), SHELL="/bin/bash",
               XDG_RUNTIME_DIR=str(home / "runtime"), XDG_CONFIG_HOME=str(home / "config"),
               XDG_STATE_HOME=str(home / "state"), XDG_DATA_HOME=str(home / "data"),
               XDG_CACHE_HOME=str(home / "cache"))
    proc = sp.Popen([binary, "--mode", mode, "--no-restore"], cwd=home, env=env)
    try:
        exercise(proc, reader, home, label, bracketed, screenshots)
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
                    run(binary, reader, tmp, mode, bracketed, args.screenshots)
        finally:
            reader.destroy()
