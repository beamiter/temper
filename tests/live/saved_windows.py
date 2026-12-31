#!/usr/bin/env python3
"""Saved window inspection, starting tab, busy and changed snapshots.

xvfb-run -a python3 tests/live/saved_windows.py build/temper
Needs Bash, xdotool and python3-tk. Add --screenshots DIR for ImageMagick.
"""
import argparse
import json
import os
from pathlib import Path
import subprocess as sp
import tempfile
import time
import tkinter as tk


def xdo(*args):
    return sp.check_output(["xdotool", *map(str, args)], text=True, timeout=10).strip()


def wait(check, message):
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        if result := check():
            return result
        time.sleep(.07)
    raise AssertionError(message)


def key(chord):
    xdo("key", "--clearmodifiers", chord)
    time.sleep(.18)


def focus(win):
    xdo("windowraise", win, "windowfocus", "--sync", win)
    time.sleep(.08)


def window(title, pid=None):
    owner = ["--pid", pid] if pid else []
    win = xdo("search", "--onlyvisible", "--sync", "--all", *owner, "--name", title).splitlines()[0]
    focus(win)
    time.sleep(.25)
    return win


def click(win, x, y):
    focus(win)
    size = dict(line.split("=") for line in xdo("getwindowgeometry", "--shell", win).splitlines())
    xdo("mousemove", "--window", win, x % int(size["WIDTH"]), y % int(size["HEIGHT"]),
        "click", 1, "mousemove", 1, 1)
    time.sleep(.25)


def exercise(home, reader, processes):
    log = home / "started"

    def shells(count):
        wait(lambda: log.exists() and len(log.read_text().splitlines()) >= count, f"Expected {count} shells")
        time.sleep(.28)
        assert len(log.read_text().splitlines()) == count, "Unexpected extra shell"
        assert not (home / "leaked").exists(), "The reviewed window token reached a shell"

    def open_app(*options):
        proc = sp.Popen([binary, *options], cwd=home)
        processes.append(proc)
        return proc, window("Temper$", proc.pid)

    def close(win, proc=None):
        click(win, -24, 25)
        if proc:
            assert proc.wait(timeout=8) == 0
        else:
            wait(lambda: win not in xdo("search", "--onlyvisible", "--name", "Temper$").splitlines(),
                 "Restored window remained open")

    def rename(title):
        key("F3")
        window("^Rename tab$", origin.pid)
        xdo("type", "--delay", 18, "--", title)
        key("Return")
        focus(first)
        assert xdo("getwindowname", first).startswith(title)

    def inspect():
        data = sp.check_output([binary, "--inspect-window", slot, "--json", "--layouts"],
                               cwd=home, timeout=8, text=True)
        assert all(secret not in data for secret in ("TestAlpha", "TestBeta", str(home)))
        return json.loads(data)["window"]

    def shot(name):
        if args.screenshots:
            sp.run(["import", "-window", dialog, args.screenshots / (name + ".png")], check=True, timeout=8)

    def status():
        click(dialog, 160, 140)
        reader.clipboard_clear()
        reader.clipboard_append("-")
        reader.update()
        key("ctrl+a")
        key("ctrl+c")
        reader.update()
        return reader.clipboard_get(type="UTF8_STRING")

    # Build the nested layout using real tabs and panes, never by writing a snapshot.
    origin, first = open_app("--no-restore")
    shells(1)
    rename("TestAlpha")
    key("ctrl+shift+t")
    shells(2)
    rename("TestBeta")
    key("ctrl+shift+e")
    shells(3)
    key("ctrl+shift+d")
    shells(4)
    key("ctrl+Page_Up")
    assert xdo("getwindowname", first).startswith("TestAlpha")
    close(first, origin)
    slot = sp.check_output([binary, "--list-windows", "--ids"], text=True, timeout=8).strip()
    assert slot.isdigit()
    info = inspect()
    assert info["selected_tab"] == 1 and info["panes_per_tab"] == [1, 3]
    assert info["layouts"] == ["pane", {"columns": ["pane", {"rows": ["pane", "pane"]}]}]
    print("PASS nested two-tab snapshot and anonymous CLI layout", flush=True)

    control, main = open_app("--no-restore")
    shells(5)
    key("F5")
    dialog = window("^Saved windows$", control.pid)
    click(dialog, -95, -34)  # Disabled before inspection.
    shells(5)
    click(dialog, -138, 34)
    reader.update()
    assert reader.clipboard_get(type="UTF8_STRING") == slot
    click(dialog, -58, 108)
    shot("01-inspected")
    label = status()
    assert all(word in label for word in ("2 tabs", "4 panes", "Saved on tab 1")), label
    click(dialog, 250, -78)
    for chord in ("Home", "Down", "Down", "Return"):
        key(chord)
    shot("02-start-tab")
    click(dialog, -95, -34)
    restored = window("^TestBeta .*Temper$")
    shells(9)
    assert control.poll() is None and xdo("getwindowname", main).endswith("Temper")
    close(restored)
    wait(lambda: slot in sp.check_output([binary, "--list-windows", "--ids"], text=True,
                                          timeout=8).splitlines(), "Restored window did not release its slot")
    assert inspect()["selected_tab"] == 2
    print("PASS selected tab 2, launched four fresh shells and kept the host", flush=True)

    focus(main)
    key("F5")
    dialog = window("^Saved windows$", control.pid)
    click(dialog, -58, 108)
    owner, other = open_app("--restore-window", slot)
    shells(13)
    click(dialog, -95, -34)
    shot("03-busy")
    busy = status()
    assert "in use" in busy, busy
    close(other, owner)
    click(dialog, -95, -34)
    shells(13)  # The failed review cannot be reused once the owner exits.
    click(dialog, -58, 34)
    click(dialog, -58, 108)
    editor, other = open_app("--restore-window", slot)
    shells(17)
    key("ctrl+shift+t")
    shells(18)
    close(other, editor)
    assert inspect()["panes_per_tab"] == [1, 3, 1]
    click(dialog, -95, -34)
    shot("04-changed")
    stale = status()
    assert "changed" in stale and stale != busy, stale
    shells(18)
    key("Escape")
    close(main, control)
    print("PASS busy and rewritten snapshots did not spawn shells")


parser = argparse.ArgumentParser()
parser.add_argument("binary", type=Path)
parser.add_argument("--screenshots", type=Path)
args = parser.parse_args()
binary = args.binary.resolve()
if args.screenshots:
    args.screenshots.mkdir(parents=True, exist_ok=True)
with tempfile.TemporaryDirectory(prefix="temper-saved-") as tmp:
    home = Path(tmp)
    (home / "config/temper").mkdir(parents=True)
    (home / "runtime").mkdir(mode=0o700)
    (home / ".bashrc").write_text(
        'unset HISTFILE\nPS1="test $ "\n'
        'if [[ -v TEMPER_REVIEWED_WINDOW ]]; then : > "$HOME/leaked"; fi\necho $$ >> "$HOME/started"\n')
    (home / "config/temper/config.toml").write_text(
        'shell = "/bin/bash"\nshow_welcome_on_startup = false\nsidebar_visible = false\n'
        'workspace_wallpaper = false\nwallpaper_animation = false\neva_companion_enabled = false\n'
        '[keybindings]\nrename_tab = "F3"\nsaved_windows = "F5"\n')
    for name in list(os.environ):
        if name not in ("DISPLAY", "XAUTHORITY", "PATH", "LD_LIBRARY_PATH", "XDG_DATA_DIRS"):
            del os.environ[name]
    os.environ.update(HOME=tmp, SHELL="/bin/bash", LC_ALL="C.UTF-8", GTK_A11Y="none",
                      G_DEBUG="fatal-criticals", GDK_BACKEND="x11", GSK_RENDERER="cairo",
                      XDG_RUNTIME_DIR=str(home / "runtime"), XDG_CONFIG_HOME=str(home / "config"),
                      XDG_STATE_HOME=str(home / "state"), XDG_DATA_HOME=str(home / "data"),
                      XDG_CACHE_HOME=str(home / "cache"))
    reader = tk.Tk()
    reader.withdraw()
    processes = []
    try:
        exercise(home, reader, processes)
    finally:
        reader.destroy()
        for proc in processes:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=4)
                except sp.TimeoutExpired:
                    proc.kill()
                    proc.wait()
