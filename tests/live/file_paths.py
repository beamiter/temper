#!/usr/bin/env python3
"""Files sidebar paths, with a private X display and Bash.
xvfb-run -a python3 -B tests/live/file_paths.py build/temper [--screenshots DIR]
"""
import argparse
import os
from pathlib import Path
import subprocess as sp
import tempfile
import time
import tkinter as tk


def exercise(proc, home, files, reader, shot):
    def wait(test, label):
        deadline = time.monotonic() + 8
        while proc.poll() is None and time.monotonic() < deadline:
            if result := test():
                return result
            time.sleep(.05)
        raise AssertionError(f"Timeout on {label}, exit={proc.poll()}")

    def xdo(*args):
        return sp.check_output(["xdotool", *map(str, args)], text=True, timeout=12).strip()

    def keys(*names):
        xdo("key", "--clearmodifiers", "--delay", 38, *names)
        time.sleep(.16)

    def clipboard():
        reader.update()
        try:
            return reader.clipboard_get(type="UTF8_STRING")
        except tk.TclError:
            return None

    def activate(tabs):
        # From the location field: folder menu, filter, Hidden, Select, then rows.
        keys("ctrl+l", *(["Tab"] * tabs), "space")

    def menu(row, multiple=False, insert=False):
        # Each file has a name and a menu, plus a checkbox in selection mode.
        activate(4 + (row + 1) * (3 if multiple else 2))
        keys(*(["Down"] * (4 if insert else 3)))

    def copy(row, expected, multiple=False):
        menu(row, multiple)
        keys("Return")
        wait(lambda: clipboard() == expected, f"Copy path {expected!r}")

    win = xdo("search", "--sync", "--onlyvisible", "--all", "--pid", proc.pid, "--name", "Temper").splitlines()[0]
    xdo("windowfocus", "--sync", win)
    wait((home / "ready").is_file, "Bash startup")
    time.sleep(.45)
    xdo("type", "--clearmodifiers", "--delay", 15, "--", "verify ")
    keys("F6")
    time.sleep(.45)
    first, outside, last = map(str, files)
    copy(0, first)
    print("PASS file row menu and single Copy path", flush=True)

    menu(0, insert=True)
    shot("01-insert")
    keys("Return")
    time.sleep(.4)
    keys("Escape", "ctrl+g")
    draft, ran = home / "draft", home / "ran"
    wait(draft.is_file, "Readline capture")
    expected = "verify '" + first.replace("'", "'\\''") + "' "
    assert draft.read_text() == expected, (draft.read_text(), expected)
    assert not ran.exists(), "Path insertion submitted the draft"
    shot("02-draft")
    keys("Return")
    wait(ran.is_file, "manual submission")
    assert ran.read_text() == first + "\n"
    print("PASS quoted Unicode path, trailing space and execution only after manual Enter", flush=True)

    keys("F6")
    time.sleep(.3)
    activate(4)
    activate(11)  # Select the third checkbox first.
    activate(5)
    shot("03-selection")
    copy(0, first + "\n" + last, True)
    copy(1, outside, True)
    print("PASS paths in visible order and outside-row isolation", flush=True)

    menu(0, multiple=True)
    replacement = home / "replacement"
    replacement.write_text("other inode")
    replacement.replace(files[2])
    keys("Return")
    time.sleep(.55)
    assert clipboard() == outside, "Stale group overwrote the clipboard"
    shot("04-stale")
    print("PASS stale selected peer left the previous clipboard intact", flush=True)


def run(binary, home, screenshots):
    work = home / "work"
    work.mkdir()
    files = [work / name for name in ("1 待办 a'b.txt", "2 outside", "3 另一个")]
    for item in files:
        item.write_text("fixture\n")
    (home / "runtime").mkdir(mode=0o700)
    (home / "config/temper").mkdir(parents=True)
    (home / "config/temper/config.toml").write_text(
        'shell="/bin/bash"\nshow_welcome_on_startup=false\nworkspace_wallpaper=false\n'
        'wallpaper_animation=false\ncommand_history_enabled=false\neva_companion_enabled=false\n'
        'ai_enabled=false\nsidebar_visible=false\nsidebar_width=320\n[keybindings]\nopen_files="F6"\n')
    (home / ".bashrc").write_text(r"""
unset HISTFILE
PS1='test $ '
verify() { printf '%s\n' "$@" > "$HOME/ran"; }
capture() { printf %s "$READLINE_LINE" > "$HOME/draft"; }
bind -x '"\C-g":capture'
echo ready > "$HOME/ready"
""")
    env = {k: os.environ[k] for k in ("DISPLAY", "XAUTHORITY", "PATH", "LD_LIBRARY_PATH", "XDG_DATA_DIRS")
           if k in os.environ}
    env.update(HOME=str(home), PWD=str(work), SHELL="/bin/bash", LC_ALL="C.UTF-8", GTK_A11Y="none",
               G_DEBUG="fatal-criticals", GDK_BACKEND="x11", GSK_RENDERER="cairo", GSETTINGS_BACKEND="memory",
               XDG_RUNTIME_DIR=str(home / "runtime"), XDG_CONFIG_HOME=str(home / "config"),
               XDG_STATE_HOME=str(home / "state"), XDG_DATA_HOME=str(home / "data"),
               XDG_CACHE_HOME=str(home / "cache"))
    os.environ.clear()
    os.environ.update(env)
    reader = tk.Tk()
    reader.withdraw()

    def shot(name):
        if screenshots:
            sp.run(["import", "-window", "root", screenshots / (name + ".png")], check=True, timeout=10)

    proc = sp.Popen([binary, "--mode", "block", "--no-restore"], cwd=work)
    try:
        exercise(proc, home, files, reader, shot)
    except Exception:
        shot("error")
        raise
    finally:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=4)
            except sp.TimeoutExpired:
                proc.kill()
                proc.wait()
        reader.destroy()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--screenshots", type=Path)
    args = parser.parse_args()
    if not __debug__ or "xvfb-run." not in os.environ.get("XAUTHORITY", ""):
        parser.error("Run under xvfb-run -a with Python assertions enabled")
    if args.screenshots:
        args.screenshots.mkdir(mode=0o700, parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="temper-paths-") as tmp:
        run(args.binary.resolve(strict=True), Path(tmp), args.screenshots)
