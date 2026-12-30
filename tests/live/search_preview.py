#!/usr/bin/env python3
"""Exercise search preview, bookmark toggling and card navigation on an isolated X11 display.

xvfb-run -a -s '-screen 0 1420x850x24' python3 search_preview.py /path/to/temper
Use --preview-only on a baseline build without Alt+J and Ctrl+Shift+B.
"""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess as sp
import tempfile
import time
import tkinter as tk


CONFIG = """
shell = "/bin/bash"
show_welcome_on_startup = false
workspace_wallpaper = false
wallpaper_animation = false
command_history_enabled = true
notify_long_blocks = false
eva_companion_enabled = false
ai_enabled = false
sidebar_visible = false
[keybindings]
filter_pinned_blocks = "F6"
"""
COMMANDS = ["echo alpha; : pair_one", "echo beta; : pair_two", "echo decoy"]
QUERY = "/^echo .*pair_/"
FIND = "^Find in terminal$"


def exercise(proc, home, reader, args):
    def wait(test, message):
        deadline = time.monotonic() + 8
        while proc.poll() is None and time.monotonic() < deadline:
            if result := test():
                return result
            time.sleep(.06)
        raise AssertionError(f"{message}, exit={proc.poll()}")

    def xdo(*args):
        return sp.check_output(["xdotool", *map(str, args)], text=True, timeout=10).strip()

    def visible(pattern):
        result = sp.run(["xdotool", "search", "--onlyvisible", "--all", "--pid", str(proc.pid),
                         "--name", pattern], text=True, stdout=sp.PIPE, timeout=5)
        return result.stdout.splitlines()[0] if result.returncode == 0 else None

    def focus(win):
        xdo("windowfocus", "--sync", win)
        time.sleep(.2)

    def key(keys):
        xdo("key", "--clearmodifiers", "--delay", 30, keys)
        time.sleep(.18)

    def text(value):
        xdo("type", "--clearmodifiers", "--delay", 16, "--", value)
        time.sleep(.32)

    def history():
        records = home / "state/temper/history.jsonl"
        try:
            return [json.loads(row)["command"] for row in records.read_text().splitlines() if row]
        except (FileNotFoundError, json.JSONDecodeError):
            return []

    def capture(win, stage):
        if args.screenshots:
            sp.run(["import", "-window", str(win), str(args.screenshots / f"{stage}.png")],
                   check=True, timeout=10)

    def copy():
        sentinel = "waiting for a fresh copy"
        reader.clipboard_clear()
        reader.clipboard_append(sentinel)
        reader.update()
        key("ctrl+shift+c")

        def changed():
            reader.update()
            try:
                value = reader.clipboard_get(type="UTF8_STRING")
            except tk.TclError:
                return None
            return value if value != sentinel else None

        return wait(changed, "Clipboard was not updated")

    def preview(win, index):
        assert visible(FIND) == win, "The preview window unexpectedly closed"
        line = copy().rstrip("\n")
        assert line == COMMANDS[index], f"Preview expected {COMMANDS[index]!r}, got {line!r}"

    def card(index):
        lines = copy().splitlines()
        expected = [COMMANDS[index], ("alpha", "beta")[index]]
        assert lines == expected, f"Wrong selected card, expected {expected!r}, got {lines!r}"

    def open_preview(query=QUERY, check_command=True):
        key("ctrl+shift+f")
        win = wait(lambda: visible(FIND), "No search window")
        focus(win)
        capture(win, "find")
        # Entry -> previous -> next -> case -> wrap -> preview.
        for _ in range(5):
            key("Tab")
        key("space")
        text(query)
        capture(win, "preview")
        if check_command:
            preview(win, 0)
        return win

    def toggle_and_jump(win, label):
        preview(win, 1)
        key("ctrl+shift+b")
        capture(win, label)
        preview(win, 1)
        key("shift+Return")
        preview(win, 0)
        key("alt+j")
        wait(lambda: not visible(FIND), "Alt+J did not close search")
        focus(main)
        capture(main, "jump-" + label)
        card(0)

    main = wait(lambda: visible("Temper"), "No main window")
    xdo("windowsize", "--sync", main, 1390, 835)
    xdo("mousemove", 1, 1)
    focus(main)
    wait((home / "ready").exists, "Bash did not start")
    time.sleep(.55)
    for command in COMMANDS:
        text(command)
        key("Return")
        wait(lambda: command in history(), f"Missing Bash command {command!r}")
        time.sleep(.35)
    assert history() == COMMANDS
    win = open_preview()
    key("F3")
    preview(win, 1)
    key("F3")
    preview(win, 0)
    key("Return")
    preview(win, 1)
    print("PASS Preview found both commands, advanced and wrapped", flush=True)
    if args.preview_only:
        key("Escape")
        focus(main)
    elif args.mode in ("unified", "shell"):
        key("Escape")
        focus(main)
        win = open_preview("/^alpha$/", False)
        assert copy().rstrip() == "alpha"
        key("alt+j")
        wait(lambda: not visible(FIND), "Verified output row could not be selected")
        focus(main)
        capture(main, "verified")
        print("PASS jumped to verified terminal output", flush=True)

        # Discard live text while retaining the cards. Neither the new prompt
        # nor new output at the old row belongs to the original record.
        cleared = r"printf '\033[2J\033[3J\033[H'; echo replacement"
        text(cleared)
        key("Return")
        wait(lambda: cleared in history(), "Clear command did not finish")
        time.sleep(.4)
        win = open_preview("/^alpha$/", False)
        key("alt+j")
        time.sleep(.25)
        assert visible(FIND) == win, "Jumped to an erased record"
        assert copy().rstrip() == "alpha"
        capture(win, "expired")
        key("Escape")
        focus(main)
        assert history() == COMMANDS + [cleared]
        print("PASS rejected an erased terminal row and kept its preview", flush=True)

        # Reflow can move the first of two identical transcripts into the
        # exact row the second used to occupy. Matching text alone is unsafe.
        for command in [r"printf '%0*d\n' $((COLUMNS - 3)) 0",
                        "echo same", "echo same", "echo after", "seq 1 90"]:
            text(command)
            key("Return")
            time.sleep(.45)
        xdo("windowsize", "--sync", main, 905, 835)
        time.sleep(.7)
        win = open_preview("/^same$/", False)
        key("F3")
        assert copy().strip() == "same"
        key("alt+j")
        time.sleep(.3)
        assert visible(FIND) == win, "Stale row accepted after identical output reflowed"
        capture(win, "reflow")
        key("Escape")
        focus(main)
        text("echo fresh-output")
        key("Return")
        wait(lambda: "echo fresh-output" in history(), "New command missing")
        time.sleep(.3)
        win = open_preview("/^fresh-output$/", False)
        assert copy().strip() == "fresh-output"
        key("alt+j")
        wait(lambda: not visible(FIND), "Fresh command rejected after resize")
        focus(main)
        print("PASS duplicate rows rejected after reflow and fresh output accepted", flush=True)
    else:
        # Bookmark the second result, not the latest completed command.
        # Move to the first match and verify its card including actual output.
        toggle_and_jump(win, "pinned")
        key("F6")
        card(1)
        print("PASS Alt+J selected the first card and the oldest bookmark was the second", flush=True)
        key("Escape")
        # A command and its output both match. One per block must skip
        # the duplicate output, and Newest first must reverse the block order.
        win = open_preview("/^(echo )?(alpha|beta)/")
        key("F3")
        assert copy().rstrip("\n") == "alpha", "Expected the first command's output"
        key("alt+i")
        preview(win, 0)
        key("F3")
        preview(win, 1)
        key("alt+n")
        preview(win, 1)
        capture(win, "filtered")
        key("F3")
        preview(win, 0)
        key("alt+n")
        preview(win, 0)
        key("F3")
        print("PASS Alt+I kept one hit per block and Alt+N reversed block order", flush=True)
        toggle_and_jump(win, "unpinned")
        key("F6")
        card(0)
        print("PASS removing the bookmark left no pinned card to navigate to", flush=True)
    if args.preview_only or args.mode in ("block", "chat"):
        assert history() == COMMANDS, "A preview action submitted a command"
    key("ctrl+shift+w")
    assert proc.wait(timeout=8) == 0


def run(args, home):
    (home / "runtime").mkdir(mode=0o700)
    (home / "config/temper").mkdir(parents=True)
    (home / "config/temper/config.toml").write_text(CONFIG)
    (home / "config/gtk-4.0").mkdir()
    (home / "config/gtk-4.0/settings.ini").write_text("[Settings]\ngtk-enable-animations=false\n")
    (home / ".bashrc").write_text("unset HISTFILE\nPS1='test $ '\necho ready > \"$HOME/ready\"\n")
    env = {k: os.environ[k] for k in ("DISPLAY", "XAUTHORITY", "PATH", "LD_LIBRARY_PATH",
                                     "XDG_DATA_DIRS") if k in os.environ}
    env.update(HOME=str(home), PWD=str(home), SHELL="/bin/bash", LC_ALL="C.UTF-8",
               GTK_A11Y="none", G_DEBUG="fatal-criticals", GDK_BACKEND="x11", GSK_RENDERER="cairo",
               GSETTINGS_BACKEND="memory", XDG_RUNTIME_DIR=str(home / "runtime"),
               XDG_CONFIG_HOME=str(home / "config"), XDG_CACHE_HOME=str(home / "cache"),
               XDG_DATA_HOME=str(home / "data"), XDG_STATE_HOME=str(home / "state"))
    reader = tk.Tk()
    reader.withdraw()
    proc = sp.Popen([args.binary, "--no-restore", "--mode", args.mode], cwd=home, env=env)
    try:
        exercise(proc, home, reader, args)
    except Exception:
        if args.screenshots:
            sp.run(["import", "-window", "root", str(args.screenshots / "failure.png")], timeout=10)
        raise
    finally:
        reader.destroy()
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
    parser.add_argument("--mode", choices=("block", "chat", "unified", "shell"), default="block")
    parser.add_argument("--preview-only", action="store_true")
    parser.add_argument("--screenshots", type=Path)
    options = parser.parse_args()
    if "xvfb-run." not in os.environ.get("XAUTHORITY", "") or not shutil.which("xdotool"):
        parser.error("Run with a fresh xvfb-run display and xdotool")
    options.binary = options.binary.resolve(strict=True)
    if options.screenshots:
        options.screenshots.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="temper-preview-") as tmp:
        run(options, Path(tmp).resolve())
