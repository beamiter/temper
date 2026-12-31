#!/usr/bin/env python3
"""Check card paging, prompt ownership and shortcut conflicts on private X11.
xvfb-run -a python3 -B tests/live/history_pages.py build/temper
"""
import argparse
import os
from pathlib import Path
import subprocess as sp
import tempfile
import time
import tkinter as tk

BASHRC = r"""
unset HISTFILE
PS1='test $ '
PROMPT_COMMAND='printf x >> "$HOME/prompts"'
capture() { printf '%s:%s' "$READLINE_POINT" "$READLINE_LINE" > "$HOME/draft"; READLINE_LINE=; READLINE_POINT=0; }
bind -x '"\C-g":capture'
bind -x '"\e[5~":echo up >> "$HOME/leak"'
bind -x '"\e[6~":echo down >> "$HOME/leak"'
"""

# A foreground program with an alternate screen must keep both page keys.
TUI = r"""
import os, termios, tty
from pathlib import Path
before = termios.tcgetattr(0)
try:
    tty.setraw(0)
    os.write(1, b"\x1b[?1049h")
    Path("ready").touch()
    data = b""
    while len(data) < 8:
        data += os.read(0, 8)
    Path("keys").write_bytes(data)
finally:
    os.write(1, b"\x1b[?1049l")
    termios.tcsetattr(0, termios.TCSANOW, before)
"""


def exercise(proc, home, reader, mode):
    def xdo(*args):
        return sp.check_output(["xdotool", *map(str, args)], timeout=10, text=True).strip()

    def key(*names):
        xdo("key", "--clearmodifiers", "--delay", 45, *names)
        time.sleep(.22)

    def wait(test, label):
        end = time.monotonic() + 8
        while proc.poll() is None and time.monotonic() < end:
            if test():
                return
            time.sleep(.05)
        raise AssertionError(f"{mode} {label} timed out, exit={proc.poll()}")

    def visible_lines():
        # Read only the body of the cards, away from the prompt, caret,
        # scrollbar and activity indicator. Avoid depending on a font or OCR.
        return sp.check_output(["import", "-window", win, "-crop", "184x280+25+214",
                                "-depth", "8", "gray:-"], timeout=10)

    def issue(text):
        xdo("type", "--delay", 16, "--", text)
        key("Return")

    win = xdo("search", "--sync", "--onlyvisible", "--all", "--pid", proc.pid, "--name", "Temper").splitlines()[0]
    xdo("windowfocus", "--sync", win)
    xdo("windowsize", "--sync", win, 1100, 740)
    xdo("mousemove", 1, 1)
    prompts = home / "prompts"
    wait(prompts.is_file, "initial prompt")
    time.sleep(.5)
    for i in range(1, 6):
        issue(f"seq {i}01 {i}24")
        wait(lambda: prompts.stat().st_size == i + 1, "next prompt")
        time.sleep(.2)

    xdo("type", "--delay", 18, "--", "draft")
    key("Left")
    bottom = visible_lines()
    key("Page_Up")
    middle = visible_lines()
    key("Page_Up")
    assert len({bottom, middle, visible_lines()}) == 3, "PageUp did not scroll twice"
    key("Page_Down")
    assert visible_lines() == middle, "PageDown did not return to the previous page"
    key("Page_Down", "Page_Down")
    assert visible_lines() == bottom, "PageDown did not stop at the bottom"
    key("ctrl+g")
    draft = home / "draft"
    wait(draft.is_file, "Readline capture")
    assert draft.read_text() == "4:draft" and not (home / "leak").exists()

    key("ctrl+Up", "shift+Up")
    selected = visible_lines()
    key("Page_Up")
    assert visible_lines() != selected, "Cannot scroll a selected range"
    key("ctrl+shift+c")
    reader.update()
    copied = reader.clipboard_get(type="UTF8_STRING")
    assert [s for s in copied.splitlines() if s.startswith("seq ")] == ["seq 401 424", "seq 501 524"], copied
    key("Escape")
    print("PASS", mode, "pages preserve draft, caret and two selected cards", flush=True)

    draft.unlink()
    key("alt+shift+f")
    key("shift+Insert", "Escape")
    key("ctrl+g")
    wait(draft.is_file, "Readline after card filter")
    assert draft.read_text() == "0:", "Pasting in the filter changed the prompt"

    issue("python3 screen.py")
    wait((home / "ready").exists, "foreground program")
    key("Page_Up", "Page_Down")
    wait((home / "keys").exists, "foreground page keys")
    assert (home / "keys").read_bytes() == b"\x1b[5~\x1b[6~"
    wait(lambda: prompts.stat().st_size == 7, "prompt after foreground program")
    print("PASS", mode, "foreground alternate screen gets both page keys", flush=True)

    key("ctrl+shift+e")
    wait(lambda: prompts.stat().st_size == 8, "second pane")
    time.sleep(.4)
    left = visible_lines()
    key("Page_Up")
    wait((home / "leak").is_file, "PageUp in an empty pane")
    assert visible_lines() == left and (home / "leak").read_text() == "up\n"
    key("ctrl+alt+Left", "Page_Up")
    assert visible_lines() != left and (home / "leak").read_text() == "up\n"
    print("PASS", mode, "filter and active pane keep their own keys", flush=True)

    # Another configured command must win even over a secondary default.
    with (home / "config/temper/config.toml").open("a") as config:
        config.write('[keybindings]\nrename_tab="Shift+Insert"\ntoggle_search="PageDown"\n')
    key("ctrl+shift+r")
    for chord, title in [("shift+Insert", "Rename tab"), ("Page_Down", "Find in terminal")]:
        key(chord)
        dialog = xdo("search", "--sync", "--onlyvisible", "--all", "--pid", proc.pid, "--name", f"^{title}$")
        xdo("windowfocus", "--sync", dialog)
        key("Escape")
        xdo("windowfocus", "--sync", win)
    print("PASS", mode, "custom shortcuts take priority", flush=True)


def run(binary, home, reader, mode):
    cfg = home / "config/temper"
    cfg.mkdir(parents=True)
    (home / "runtime").mkdir(mode=0o700)
    (cfg / "config.toml").write_text(
        'shell="/bin/bash"\nshow_welcome_on_startup=false\nworkspace_wallpaper=false\n'
        'wallpaper_animation=false\nsidebar_visible=false\ncommand_history_enabled=false\n'
        'eva_companion_enabled=false\nai_enabled=false\n')
    (home / ".bashrc").write_text(BASHRC)
    (home / "screen.py").write_text(TUI)
    env = dict(os.environ, HOME=str(home), PWD=str(home), SHELL="/bin/bash",
               XDG_RUNTIME_DIR=str(home / "runtime"), XDG_CONFIG_HOME=str(home / "config"),
               XDG_STATE_HOME=str(home / "state"), XDG_DATA_HOME=str(home / "data"),
               XDG_CACHE_HOME=str(home / "cache"))
    proc = sp.Popen([binary, "--mode", mode, "--no-restore"], cwd=home, env=env)
    try:
        exercise(proc, home, reader, mode)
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
    parser.add_argument("--mode", choices=("block", "chat"))
    args = parser.parse_args()
    if not __debug__ or "xvfb-run." not in os.environ.get("XAUTHORITY", ""):
        parser.error("Run under xvfb-run -a with assertions enabled")
    binary = args.binary.resolve(strict=True)
    keep = ("DISPLAY", "XAUTHORITY", "PATH", "LD_LIBRARY_PATH", "XDG_DATA_DIRS")
    env = {k: os.environ[k] for k in keep if k in os.environ}
    os.environ.clear()
    os.environ.update(env, LC_ALL="C.UTF-8", GTK_A11Y="none", GDK_BACKEND="x11", GSK_RENDERER="cairo",
                      GSETTINGS_BACKEND="memory", G_DEBUG="fatal-criticals", MAGICK_THREAD_LIMIT="1")
    with tempfile.TemporaryDirectory(prefix="temper-pages-") as tmp:
        os.environ["HOME"] = tmp
        reader = tk.Tk()
        reader.withdraw()
        try:
            for mode in ([args.mode] if args.mode else ["block", "chat"]):
                run(binary, Path(tmp) / mode, reader, mode)
        finally:
            reader.destroy()
