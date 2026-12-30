#!/usr/bin/env python3
"""Under Xvfb, check deletion, Undo, live Delete and tab shortcut overrides.
xvfb-run -a -s '-screen 0 1420x850x24' python3 tests/live/card_edit.py build/temper
"""
import json
import os
from pathlib import Path
import re
import subprocess as sp
import sys
import tempfile
import time

binary = str(Path(sys.argv[1]).resolve())
mode = sys.argv[2] if len(sys.argv) > 2 else "block"
if mode not in {"block", "chat"}:
    raise SystemExit("Expected block or chat")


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
        if not (140 < w < 530 and 130 <= h <= 450 and x <= 550 <= x + w and 45 <= y <= 190):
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
    exports = home / "data/temper/exports"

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

    def snapshot():
        # Each F2 export has a new UUID. Ignore all earlier files, even when
        # several checks land within the same timestamp granularity.
        previous = set(exports.glob("session-*.json"))
        key("F2")

        def data():
            files = set(exports.glob("session-*.json")) - previous
            if not files:
                return None
            assert len(files) == 1, files
            try:
                return json.loads(files.pop().read_text())
            except (FileNotFoundError, json.JSONDecodeError):
                return None
        return wait_for(data, "No fresh, nonempty F2 session JSON export")

    def verify(label, expected):
        got = snapshot()
        if got != expected:
            raise AssertionError(f"{label}\nExpected {expected!r}\nObserved {got!r}")
        print(mode, label, [row["cmd"] for row in got], flush=True)

    def terminal_focus():
        # An unbound Ctrl+Tab may traverse GTK widgets. Focus the VTE in the
        # current tab without changing which tab is active.
        xdo("mousemove", "--window", window, 740, 778)
        xdo("click", 1)
        time.sleep(.2)

    commands = ["echo alpha", "echo beta", "echo gamma"]
    for command in commands:
        issue(command)
    original = snapshot()
    assert [r["cmd"] for r in original] == commands, original
    assert len({r["id"] for r in original}) == 3, original

    # The two youngest cards are selected in reverse order. Holding Delete
    # must not remove the surviving card, nor make Undo a two-step operation.
    key("ctrl+Up")
    key("shift+Up")
    xdo("keydown", "Delete")
    try:
        time.sleep(1.25)
    finally:
        xdo("keyup", "Delete")
    time.sleep(.35)
    verify("held Delete on two cards", original[:1])
    key("F10")
    verify("one Undo restores both cards", original)

    # The keyboard selection is deliberately different from the clicked card.
    key("ctrl+Up")
    before = popups()
    xdo("mousemove", "--window", window, 550, 134)
    xdo("click", 3)

    def new_popup():
        for xid, bounds in popups().items():
            if xid not in before:
                return bounds

    width, height, left, top = wait_for(new_popup, "No right-click menu on the oldest card")
    print("Card menu geometry", width, height, left, top, flush=True)
    time.sleep(.35)
    # On this 1420 x 850 GTK fixture, Insert at prompt is the last row and
    # Delete block is one 30px row above it. Avoid an Enter key activation.
    xdo("mousemove", left + width // 2, top + height - 56)
    time.sleep(.16)
    xdo("click", 1)
    time.sleep(.65)
    assert not new_popup(), "The card menu did not close"
    verify("right-click removes the clicked card", original[1:])
    key("F10")
    verify("Undo restores the clicked card", original)

    # With no highlighted card, Readline must receive Delete. Removing the
    # trailing X at point produces a harmless command with a different name.
    xdo("type", "--delay", 22, "--", "echo ORDINARYX")
    key("Left")
    key("Delete")
    key("Return")
    wait_for(lambda: last() == "echo ORDINARY", "Delete did not edit the Bash prompt")
    time.sleep(.4)
    first_tab = snapshot()
    assert first_tab[:-1] == original and first_tab[-1]["cmd"] == "echo ORDINARY", first_tab
    print(mode, "unselected Delete edited the live prompt", flush=True)

    # The app uses one global history, so compare the active pane's session
    # exports instead of its history, current directory or window title.
    key("ctrl+shift+t")
    wait_for(lambda: (home / "ready").read_text().count("ready") >= 2, "Second Bash did not start")
    time.sleep(.6)
    issue("echo SECOND_TAB")
    second_tab = snapshot()
    assert [r["cmd"] for r in second_tab] == ["echo SECOND_TAB"], second_tab
    key("ctrl+Tab")
    terminal_focus()
    verify("next_tab reassigned to F3 releases Ctrl+Tab", second_tab)
    key("ctrl+shift+Tab")
    terminal_focus()
    verify("prev_tab disabled releases Ctrl+Shift+Tab", second_tab)
    key("F3")
    verify("custom F3 switches tabs", first_tab)
    key("ctrl+shift+w")
    time.sleep(.35)
    key("ctrl+shift+w")
    assert proc.wait(timeout=12) == 0
    print(mode, "all card-edit checks passed", flush=True)


with tempfile.TemporaryDirectory(prefix="temper-card-edit-") as temp:
    home = Path(temp)
    (home / "config/temper").mkdir(parents=True)
    (home / "runtime").mkdir(mode=0o700)
    (home / ".bashrc").write_text("PS1='test $ '\necho ready >> \"$HOME/ready\"\n")
    (home / "config/temper/config.toml").write_text(
        'shell = "/bin/bash"\nshow_welcome_on_startup = false\n'
        'workspace_wallpaper = false\nwallpaper_animation = false\neva_companion_enabled = false\n'
        '[keybindings]\nexport_session_json = "F2"\nundo_clear_blocks = "F10"\n'
        'next_tab = "F3"\nprev_tab = false\n')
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
