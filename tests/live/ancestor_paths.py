#!/usr/bin/env python3
"""Check the local Files parent menu on an isolated X display.
xvfb-run -a -s '-screen 0 1420x850x24' python3 -B tests/live/ancestor_paths.py build/temper [--screenshots DIR]
"""
import argparse
import os
from pathlib import Path
import subprocess as sp
import tempfile
import time
import tkinter as tk


def fixture(home):
    (home / "runtime").mkdir(mode=0o700)
    (home / "config/temper").mkdir(parents=True)
    (home / "config/temper/config.toml").write_text(
        'shell="/bin/bash"\nshow_welcome_on_startup=false\nworkspace_wallpaper=false\n'
        'wallpaper_animation=false\ncommand_history_enabled=false\neva_companion_enabled=false\n'
        'ai_enabled=false\nsidebar_visible=false\nsidebar_width=320\nfont_scale=1.2\n'
        '[keybindings]\nopen_files="F6"\n')
    (home / ".bashrc").write_text(r"""
unset HISTFILE
PS1='\[\e[1;36m\]$\[\e[0m\] '
PROMPT_COMMAND='printf x >> "$HOME/ready"'
capture() { printf %s "$READLINE_LINE" > "$HOME/draft"; pwd > "$HOME/cwd"; }
bind -x '"\C-g":capture'
""")
    target = home / "work/railboard/春季 时刻表"
    branch = target / "Regional departures and platform changes for the Kansai area"
    leaf = branch / "West Japan/春季 时刻表/Kyoto"
    leaf.mkdir(parents=True)
    for folder in ("Archive", "Station notes", "周末 加班车"):
        (target / folder).mkdir()
    for filename in ("README.md", "schedule.csv", "platforms.txt"):
        (target / filename).write_text("Fixture\n")
    (leaf / "departures.csv").write_text(
        "07:10,Tokyo,Nozomi 202,11\n07:24,Osaka,Hikari 531,14\n07:45,Nara,Miyakoji,8\n"
        "07:56,Nagoya,Kodama 702,12\n08:15,Osaka,Hikari 533,14\n08:30,Tokyo,Nozomi 208,11\n")
    return leaf, target


def exercise(proc, home, reader, leaf, target, output):
    def wait(test, what):
        end = time.monotonic() + 8
        while proc.poll() is None and time.monotonic() < end:
            if test():
                return
            time.sleep(.06)
        raise AssertionError(f"Missing {what}, exit={proc.poll()}")

    def xdo(*args):
        return sp.check_output(["xdotool", *map(str, args)], text=True, timeout=10).strip()

    def keys(*chords):
        xdo("key", "--clearmodifiers", "--delay", 60, *chords)
        time.sleep(.23)

    def text(value):
        xdo("type", "--clearmodifiers", "--delay", 10, "--", value)

    def shot(name):
        if output:
            xdo("mousemove", 1, 1)
            time.sleep(.35)
            sp.run(["import", "-window", "root", output / (name + ".png")], check=True, timeout=10)

    def location(expected):
        reader.clipboard_clear()
        reader.clipboard_append("unmodified")
        reader.update()
        keys("ctrl+l", "ctrl+c")
        reader.update()
        actual = reader.clipboard_get(type="UTF8_STRING")
        assert actual == str(expected), f"Expected {expected}, got {actual!r}"

    win = xdo("search", "--sync", "--onlyvisible", "--all", "--pid", proc.pid,
              "--name", "Temper").splitlines()[0]
    xdo("windowfocus", "--sync", win)
    if output:
        xdo("windowsize", win, 1420, 850)
    log = home / "ready"
    wait(log.is_file, "Bash prompt")
    time.sleep(.5)
    for command in ("cat departures.csv", "cut -d, -f2 departures.csv | sort | uniq -c"):
        before = log.stat().st_size
        text(command)
        keys("Return")
        wait(lambda: log.stat().st_size == before + 1, command)
        time.sleep(.3)
    keys("ctrl+l")
    draft = "sort -t, -k2,2 departures.csv"
    text(draft)
    prompts = log.stat().st_size
    keys("F6")
    time.sleep(.45)
    location(leaf)
    keys("alt+Down", "Down", "Down", "Down")
    shot("01-parent-folders")
    keys("Return")
    time.sleep(.4)
    location(target)
    shot("02-selected-parent")
    keys("alt+Left")
    location(leaf)
    keys("alt+Right")
    location(target)
    keys("alt+Left")
    location(leaf)
    print("PASS exact ancestor with Chinese, spaces and a repeated name, Back and Forward", flush=True)

    text("unsubmitted address")
    keys("alt+Down", "Escape")
    location("unsubmitted address")
    keys("alt+Down", "Return")
    time.sleep(.4)
    location(leaf.parent)
    keys("alt+Left")
    location(leaf)
    print("PASS Escape preserves the address draft and choices use the loaded folder", flush=True)

    # Mouse opens the same menu without adding a Tab stop to the toolbar.
    xdo("mousemove", "--window", win, 267, 178, "click", 1)
    time.sleep(.24)
    keys("Down", "Return")
    time.sleep(.4)
    location(leaf.parent.parent)
    keys("alt+Down")
    keys("alt+Left")
    time.sleep(.3)
    location(leaf)
    print("PASS address icon and history while the menu is open", flush=True)

    keys("alt+Down")
    moved = leaf.with_name("previous")
    leaf.rename(moved)
    leaf.mkdir()
    try:
        keys("Return")
        time.sleep(.55)
        location(leaf)
    finally:
        leaf.rmdir()
        moved.rename(leaf)
    print("PASS a replaced directory invalidated the open menu", flush=True)

    # Keep the leaf's identity intact but replace its parent beneath an open menu.
    keys("alt+Down")
    parent = leaf.parent
    previous = parent.with_name("previous")
    original = leaf.stat()
    parent.rename(previous)
    parent.mkdir()
    (previous / leaf.name).rename(leaf)
    assert os.path.samestat(original, leaf.stat()) and not parent.samefile(previous)
    keys("Return")
    time.sleep(.55)
    location(leaf)
    keys("F5")
    time.sleep(.4)
    keys("alt+Down", "Return")
    time.sleep(.4)
    location(parent)
    keys("alt+Left")
    location(leaf)
    print("PASS a replaced parent requires a refresh even when the original leaf returns", flush=True)

    keys("Escape", "ctrl+g")
    wait((home / "cwd").is_file, "Readline capture")
    assert (home / "draft").read_text() == draft
    assert (home / "cwd").read_text().strip() == str(leaf)
    assert log.stat().st_size == prompts
    print("PASS original terminal draft and working directory preserved")


def run(binary, home, output):
    leaf, target = fixture(home)
    env = {k: os.environ[k] for k in ("DISPLAY", "XAUTHORITY", "PATH", "LD_LIBRARY_PATH", "XDG_DATA_DIRS")
           if k in os.environ}
    env.update(HOME=str(home), PWD=str(leaf), SHELL="/bin/bash", LC_ALL="C.UTF-8", GTK_A11Y="none",
               G_DEBUG="fatal-criticals", GDK_BACKEND="x11", GSK_RENDERER="cairo", GSETTINGS_BACKEND="memory",
               XDG_RUNTIME_DIR=str(home / "runtime"), XDG_CONFIG_HOME=str(home / "config"),
               XDG_STATE_HOME=str(home / "state"), XDG_DATA_HOME=str(home / "data"),
               XDG_CACHE_HOME=str(home / "cache"), MAGICK_THREAD_LIMIT="1")
    os.environ.clear()
    os.environ.update(env)
    reader = tk.Tk()
    reader.withdraw()
    proc = sp.Popen([binary, "--mode", "block", "--no-restore"], cwd=leaf)
    try:
        exercise(proc, home, reader, leaf, target, output)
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
    with tempfile.TemporaryDirectory(prefix="temper-parents-") as tmp:
        run(args.binary.resolve(strict=True), Path(tmp), args.screenshots)
