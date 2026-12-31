#!/usr/bin/env python3
"""Run under a private X display: xvfb-run -a python3 -B tests/live/tab_rename.py build/temper."""
import os
from pathlib import Path
import subprocess as sp
import sys
import tempfile
import time


def xdo(*args):
    return sp.check_output(["xdotool", *map(str, args)], text=True, timeout=10).strip()


def key(name):
    xdo("key", "--clearmodifiers", name)
    time.sleep(.15)


def exercise(proc, home):
    def wait(test, label):
        end = time.monotonic() + 6
        while proc.poll() is None and time.monotonic() < end:
            if value := test():
                return value
            time.sleep(.06)
        raise AssertionError(f"Missing {label}, exit={proc.poll()}")

    def windows(title):
        try:
            return xdo("search", "--onlyvisible", "--all", "--pid", proc.pid, "--name", title)
        except sp.CalledProcessError:
            return ""

    win = wait(lambda: windows("Temper$"), "main window")
    xdo("windowfocus", "--sync", win)

    def title(name):
        wait(lambda: xdo("getwindowname", win).startswith(name + " "), f"tab {name}")

    def rename(point, text, private=False):
        # The first click can switch pages, destroying the original tab button.
        time.sleep(.45)
        xdo("mousemove", "--window", win, *point, "click", "--repeat", 2, "--delay", 100, 1)
        dialog = wait(lambda: windows("^Rename tab$"), f"rename dialog at {point}")
        xdo("windowfocus", "--sync", dialog)
        if text is None:
            key("Escape")
        else:
            # Append at the end to detect a private title leaked into the entry.
            key("End" if private else "ctrl+a")
            xdo("type", "--delay", 12, "--", text)
            key("Return")
        wait(lambda: not windows("^Rename tab$"), "dismissal")
        xdo("windowfocus", "--sync", win)
        if text:
            title("Private" if private else text)

    wait(lambda: (home / "ready").exists(), "first shell")
    key("ctrl+shift+t")
    wait(lambda: (home / "ready").read_text().count("\n") == 2, "second shell")
    xdo("type", "--delay", 12, "--", "echo preserved > draft")
    for layout, first, second in (("Top", (430, 70), (616, 70)), ("Side", (58, 252), (58, 290))):
        if layout == "Side":
            key("ctrl+alt+b")
        rename(first, layout + "First")   # background tab
        rename(first, None)              # current tab, Escape
        title(layout + "First")
        rename(second, layout + "Second")
        time.sleep(.45)
        # Deliberately put both titles within GTK's double-click distance.
        xdo("mousemove", "--window", win, *first, "click", 1,
            "mousemove", "--window", win, *second, "click", 1,
            "mousemove", "--window", win, *first, "click", 1)
        time.sleep(.2)
        assert not windows("^Rename tab$"), f"{layout}: two adjacent tabs renamed"
        title(layout + "First")
        key("ctrl+2")
        title(layout + "Second")
        print(f"PASS {layout}: background, active, cancel and adjacent titles", flush=True)

    assert not (home / "draft").exists()
    key("Return")
    wait(lambda: (home / "draft").exists(), "preserved prompt")
    assert (home / "draft").read_text() == "preserved\n"
    key("F4")
    title("Private")
    rename(second, "NewName", private=True)
    key("F4")
    title("NewName")
    print("PASS prompt preserved and private name concealed in both the entry and window")
    key("ctrl+shift+w")
    key("ctrl+shift+w")
    assert proc.wait(timeout=8) == 0


if (not __debug__ or len(sys.argv) != 2 or "xvfb-run." not in os.environ.get("XAUTHORITY", "")
        or not os.environ.get("DISPLAY", "").startswith(":")):
    sys.exit("Run using xvfb-run -a python3 -B tests/live/tab_rename.py build/temper")

with tempfile.TemporaryDirectory(prefix="temper-rename-") as tmp:
    home = Path(tmp)
    (home / "runtime").mkdir(mode=0o700)
    (home / "config/temper").mkdir(parents=True)
    (home / "config/gtk-4.0").mkdir()
    (home / "config/gtk-4.0/settings.ini").write_text(
        "[Settings]\ngtk-double-click-time=370\ngtk-double-click-distance=240\n")
    (home / "config/temper/config.toml").write_text(
        'shell = "/bin/bash"\nshow_welcome_on_startup = false\ntab_placement = "top"\n'
        'workspace_wallpaper = false\nwallpaper_animation = false\n'
        'ai_enabled = false\neva_companion_enabled = false\n[keybindings]\ntoggle_tab_privacy = "F4"\n')
    (home / ".bashrc").write_text('unset HISTFILE\nPS1="test $ "\necho $$ >> "$HOME/ready"\n')
    env = {k: os.environ[k] for k in ("DISPLAY", "XAUTHORITY", "PATH", "LD_LIBRARY_PATH", "XDG_DATA_DIRS")
           if k in os.environ}
    env.update(HOME=tmp, XDG_CONFIG_HOME=tmp + "/config", XDG_STATE_HOME=tmp + "/state",
               XDG_RUNTIME_DIR=tmp + "/runtime", XDG_CACHE_HOME=tmp + "/cache", XDG_DATA_HOME=tmp + "/data",
               SHELL="/bin/bash", LC_ALL="C.UTF-8", G_DEBUG="fatal-criticals", GTK_A11Y="none",
               GDK_BACKEND="x11", GSK_RENDERER="cairo")
    proc = sp.Popen([str(Path(sys.argv[1]).resolve()), "--no-restore", "--mode", "shell"], cwd=home, env=env)
    try:
        exercise(proc, home)
    finally:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=4)
            except sp.TimeoutExpired:
                proc.kill()
                proc.wait()
