#!/usr/bin/env python3
"""Test native label selection and whole-card drags in a private X session.
xvfb-run -a python3 -B tests/live/card_drag.py build/temper [--mode chat] [--screenshots DIR]
"""
import argparse
import os
from pathlib import Path
import subprocess as sp
import tempfile
import time
import tkinter as tk


def exercise(proc, home, reader, mode, screenshots):
    def xdo(*args):
        return sp.check_output(["xdotool", *map(str, args)], timeout=12, text=True).strip()

    def wait(test, label):
        end = time.monotonic() + 8
        while proc.poll() is None and time.monotonic() < end:
            if result := test():
                return result
            time.sleep(.06)
        raise AssertionError(f"{mode} {label} timed out, exit={proc.poll()}")

    def shot(name):
        if screenshots:
            sp.run(["import", "-window", win, screenshots / f"{mode}-{name}.png"], check=True, timeout=10)

    def key(name):
        xdo("key", "--clearmodifiers", name)
        time.sleep(.18)

    def copy(output_only=False):
        reader.clipboard_clear()
        reader.clipboard_append("unchanged")
        reader.update()
        key("ctrl+alt+shift+c" if output_only else "ctrl+shift+c")

        def fresh():
            reader.update()
            try:
                text = reader.clipboard_get(type="UTF8_STRING")
                return text if text != "unchanged" else None
            except tk.TclError:
                return None

        return wait(fresh, "fresh clipboard")

    def drag(x, y, end_x, end_y, interrupt=False):
        # Begin with a horizontal native text selection, then cross the cards.
        xdo("mousemove", "--window", win, x, y, "mousedown", 1, "sleep", ".08",
            "mousemove", "--window", win, end_x, y, "sleep", ".12",
            "mousemove", "--window", win, end_x, end_y, "sleep", ".12")
        try:
            if interrupt:
                # --clearmodifiers also releases the held mouse button.
                xdo("key", "ctrl+shift+t")
                wait(lambda: prompts.stat().st_size == 5, "tab switch during drag")
        finally:
            xdo("mouseup", 1)
        if interrupt:
            key("ctrl+Page_Up")
        time.sleep(.3)

    win = xdo("search", "--sync", "--onlyvisible", "--all", "--pid", proc.pid, "--name", "Temper").splitlines()[0]
    xdo("windowfocus", "--sync", win)
    prompts = home / "prompts"
    wait(prompts.exists, "Bash startup")
    time.sleep(.5)
    output = ["alpha0123456789abcde", "bravo0123456789abcde", "charl0123456789abcde"]
    for i, text in enumerate(output):
        xdo("type", "--delay", 12, "--", "echo " + text)
        key("Return")
        wait(lambda: prompts.stat().st_size == i + 2, "next prompt")
        time.sleep(.25)

    def native(label, y):
        drag(29, y, 68, y)
        shot(label)
        text = copy()
        assert 1 < len(text) < len(output[0]) and text in output[0], text
        print("PASS", mode, label, "native character selection", repr(text), flush=True)

    def verify(label, selected):
        shot(label)
        transcript = "".join(f"echo {text}\n{text}\n" for text in selected)
        assert (got := copy()) == transcript, (label, got, transcript)
        assert (got := copy(True)) == "".join(text + "\n" for text in selected), (label, got)
        print("PASS", mode, label, "full transcript and output only", flush=True)

    # With one-line outputs, the non-compact cards are 80px apart.
    if mode == "block":
        drag(45, 162, 118, 242, interrupt=True)
        reader.clipboard_clear()
        reader.clipboard_append("untouched")
        reader.update()
        key("ctrl+shift+c")
        time.sleep(.3)
        reader.update()
        assert reader.clipboard_get(type="UTF8_STRING") == "untouched", "Interrupted range survived"
        print("PASS tab switch cancels unfinished drag", flush=True)
    native("single", 162)
    drag(30, 242, 125, 322)
    verify("forward", output[1:])
    key("Escape")
    drag(30, 322, 125, 162)
    verify("reverse", output)
    # The range bar adds 44px. Text must not move until the button is up.
    native("replace-range", 206)
    drag(152, 134, 246, 214)
    verify("headers", output[:2])


def run(binary, home, reader, mode, screenshots):
    cfg = home / "config/temper"
    cfg.mkdir(parents=True)
    (home / "runtime").mkdir(mode=0o700)
    (cfg / "config.toml").write_text(
        'shell="/bin/bash"\nshow_welcome_on_startup=false\nworkspace_wallpaper=false\n'
        'wallpaper_animation=false\nsidebar_visible=false\ncommand_history_enabled=false\n'
        'eva_companion_enabled=false\nai_enabled=false\n')
    (home / ".bashrc").write_text("unset HISTFILE\nPS1='test $ '\nPROMPT_COMMAND='printf x >> \"$HOME/prompts\"'\n")
    env = dict(os.environ, HOME=str(home), PWD=str(home), SHELL="/bin/bash",
               XDG_RUNTIME_DIR=str(home / "runtime"), XDG_CONFIG_HOME=str(home / "config"),
               XDG_STATE_HOME=str(home / "state"), XDG_DATA_HOME=str(home / "data"),
               XDG_CACHE_HOME=str(home / "cache"))
    proc = sp.Popen([binary, "--mode", mode, "--no-restore"], cwd=home, env=env)
    try:
        exercise(proc, home, reader, mode, screenshots)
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
                      GSETTINGS_BACKEND="memory", G_DEBUG="fatal-criticals", MAGICK_THREAD_LIMIT="1")
    with tempfile.TemporaryDirectory(prefix="temper-drag-") as tmp:
        os.environ["HOME"] = tmp
        reader = tk.Tk()
        reader.withdraw()
        try:
            for mode in ([args.mode] if args.mode else ["block", "chat"]):
                run(binary, Path(tmp) / mode, reader, mode, args.screenshots)
        finally:
            reader.destroy()
