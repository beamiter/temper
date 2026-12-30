#!/usr/bin/env python3
"""Optional end-to-end check under a fresh 1420 x 850 Xvfb display."""
import json
import os
from pathlib import Path
import re
import subprocess as sp
import sys
import tempfile
import time

binary = str(Path(sys.argv[1]).resolve())
mode = sys.argv[2]
assert mode in {"block", "chat", "unified"}


def out(*args):
    return sp.check_output(list(map(str, args)), text=True, timeout=15, errors="replace")


def xdo(*args):
    return out("xdotool", *args)


def key(key_name):
    xdo("key", "--clearmodifiers", key_name)
    time.sleep(.3)


def wait_for(check, message):
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline and proc.poll() is None:
        value = check()
        if value:
            return value
        time.sleep(.08)
    raise AssertionError(f"{message}, exit={proc.poll()}")


def popups():
    # GTK popovers use override-redirect surfaces under X11. Their dimensions
    # include the drop shadow. Do not assume a particular GTK title or XID.
    tree = out("xwininfo", "-root", "-tree")
    candidates = {}
    for line in tree.splitlines():
        m = re.match(r"\s*(0x[0-9A-Fa-f]+)\b.*?\s(\d+)x(\d+)[+-]\d+[+-]\d+\s+([+-]\d+)([+-]\d+)", line)
        if not m:
            continue
        w, h, x, y = map(int, m.groups()[1:])
        if not (140 < w < 530 and 130 <= h <= 450 and x <= 550 <= x+w and 45 <= y <= 190):
            continue
        if "IsViewable" in out("xwininfo", "-id", m[1]):
            candidates[m[1]] = (w, h, x, y)
    return candidates


def exercise():
    window = xdo("search", "--sync", "--onlyvisible", "--all", "--pid", proc.pid, "--name", "Temper").splitlines()[0]
    xdo("windowfocus", "--sync", window)
    xdo("windowsize", "--sync", window, "1420", "850")
    xdo("mousemove", "1", "1")
    wait_for(lambda: (home / "ready").exists(), "Bash startup failed")
    time.sleep(.85)
    history = home / "state/temper/history.jsonl"
    trail = home / "trail"

    def last():
        try:
            data = history.read_text().splitlines()
            return data and json.loads(data[-1])["command"]
        except (FileNotFoundError, json.JSONDecodeError):
            return None

    def issue(command):
        xdo("type", "--delay", "22", "--", command)
        key("Return")
        wait_for(lambda: last() == command, f"History did not record {command!r}")
        time.sleep(.4)

    first = "echo picked; echo picked >> trail"
    latest = "echo guard; echo guard >> trail"
    issue(first)
    issue(latest)
    expected = "picked\nguard\n"
    assert trail.read_text() == expected
    # The keyboard target deliberately differs from the right-click target.
    key("ctrl+Up")
    before = popups()
    y = 111 if mode == "unified" else 134
    xdo("mousemove", "--window", window, 550, y)
    xdo("click", 3)

    def new_popup():
        for xid, bounds in popups().items():
            if xid not in before:
                return bounds

    width, height, left, top = wait_for(new_popup, "No command menu on the first record")
    print("Menu geometry", width, height, left, top, flush=True)
    time.sleep(.35)
    # Insert at prompt is the final row of a one-record menu. Click the item
    # itself, never use Enter to select it (that would mask an execution bug).
    xdo("mousemove", left + width // 2, top + height - 33)
    time.sleep(.16)
    xdo("click", 1)
    time.sleep(.8)
    assert not new_popup(), "Menu did not close after Insert at prompt"
    assert last() == latest and trail.read_text() == expected, "Unexpected execution before Enter"
    # This suffix also proves that the line remained editable at the prompt.
    suffix = " && echo confirmed >> trail"
    xdo("type", "--delay", "24", "--", suffix)
    time.sleep(.3)
    assert trail.read_text() == expected
    key("Return")
    wait_for(lambda: last() == first + suffix, "The first card's command was not inserted")
    assert trail.read_text() == expected + "picked\nconfirmed\n", trail.read_text()
    key("ctrl+shift+w")
    assert proc.wait(timeout=12) == 0
    print(mode, "right click inserted only the clicked command, execution waited for Enter")


with tempfile.TemporaryDirectory(prefix="temper-menu-") as temp:
    home = Path(temp)
    (home / "config/temper").mkdir(parents=True)
    (home / "runtime").mkdir(mode=0o700)
    (home / ".bashrc").write_text("PS1='test $ '\n: > \"$HOME/ready\"\n")
    (home / "config/temper/config.toml").write_text(
        'shell = "/bin/bash"\nshow_welcome_on_startup = false\n'
        'workspace_wallpaper = false\nwallpaper_animation = false\neva_companion_enabled = false\n')
    env = {k: os.environ[k] for k in ("DISPLAY", "XAUTHORITY", "PATH", "LD_LIBRARY_PATH", "XDG_DATA_DIRS")
           if k in os.environ}
    env.update(HOME=temp, SHELL="/bin/bash", LC_ALL="C.UTF-8", GTK_A11Y="none",
               G_DEBUG="fatal-criticals", GDK_BACKEND="x11", GSK_RENDERER="cairo",
               XDG_RUNTIME_DIR=str(home / "runtime"), XDG_CONFIG_HOME=str(home / "config"),
               XDG_STATE_HOME=str(home / "state"), XDG_DATA_HOME=str(home / "data"),
               XDG_CACHE_HOME=str(home / "cache"))
    proc = sp.Popen([binary, "--no-restore", "--mode", mode], cwd=home, env=env)
    try:
        exercise()
    except Exception:
        print(out("xwininfo", "-root", "-tree")[:2400], file=sys.stderr)
        history = home / "state/temper/history.jsonl"
        if history.exists():
            print(history.read_text(), file=sys.stderr)
        raise
    finally:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=4)
            except sp.TimeoutExpired:
                proc.kill()
                proc.wait()
