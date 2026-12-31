#!/usr/bin/env python3
"""Review saved Workspace sources against a fresh, offline Eva coordinator.

xvfb-run -a -s '-screen 0 1420x850x24' python3 -B tests/live/workspace_eva.py build/temper --daemon /path/to/jcompaniond
Requires python3-tk and xdotool. --screenshots additionally requires ImageMagick.
Only test stale or cancelled submissions. No provider or account is required.
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess as sp
import tempfile
import time
import tkinter as tk

from workspace_host import WorkspaceHost, TASK, RUN


def exercise(proc, home, repo, env, shots, reader, host):
    def xdo(*args):
        return sp.check_output(["xdotool", *map(str, args)], env=env, cwd=repo,
                               timeout=10, text=True).strip()

    def wait(check, reason):
        deadline = time.monotonic() + 12
        while proc.poll() is None and time.monotonic() < deadline:
            if value := check():
                return value
            time.sleep(.06)
        raise AssertionError(f"{reason}, exit={proc.poll()}")

    def find(title):
        result = sp.run(["xdotool", "search", "--onlyvisible", "--all", "--pid", str(proc.pid),
                         "--name", title], env=env, cwd=repo, stdout=sp.PIPE, text=True, timeout=5)
        return result.stdout.splitlines()[0] if not result.returncode else None

    def key(chord):
        xdo("key", "--clearmodifiers", chord)
        time.sleep(.16)

    def focus(win):
        xdo("windowfocus", "--sync", win)
        time.sleep(.1)

    def window(title):
        win = wait(lambda: find(title), f"{title} did not open")
        focus(win)
        time.sleep(.25)
        return win

    def click(win, x, y):
        focus(win)
        size = dict(row.split("=", 1) for row in xdo("getwindowgeometry", "--shell", win).splitlines())
        x += int(size["WIDTH"]) if x < 0 else 0
        y += int(size["HEIGHT"]) if y < 0 else 0
        xdo("mousemove", "--window", win, x, y, "click", 1, "mousemove", 1, 1)
        time.sleep(.24)

    def shot(win, name):
        if shots:
            time.sleep(.2)
            sp.run(["import", "-window", win, shots / (name + ".png")], check=True, timeout=10)

    def copied(win, required, x=280, y=182):
        click(win, x, y)

        def read():
            reader.clipboard_clear()
            reader.clipboard_append("not copied")
            reader.update()
            key("ctrl+a")
            key("ctrl+c")
            reader.update()
            text = reader.clipboard_get(type="UTF8_STRING")
            return text if required in text else None

        data = wait(read, f"Missing {required!r} in the text view")
        click(win, x, y)  # Clear the temporary selection.
        return data

    main = window("Temper")
    xdo("windowsize", "--sync", main, 1250, 800)
    wait((home / "ready").exists, "Bash startup")
    time.sleep(1.45)
    key("F6")
    project = window("^Eva project$")
    xdo("type", "--clearmodifiers", "--delay", 15, "--", host.project)
    shot(project, "01-project")
    key("Return")
    wait(lambda: not find("^Eva project$"), "Project not assigned")
    focus(main)
    time.sleep(.65)
    key("F7")
    ask = window("^Ask Eva$")
    time.sleep(.87)
    shot(ask, "02-ask")
    click(ask, 320, 18)
    time.sleep(.44)
    shot(ask, "03-materials")
    draft = "Local draft remains private."
    click(ask, 108, 165)
    xdo("type", "--clearmodifiers", "--delay", 12, "--", draft)
    title = "^Workspace .*Saved materials$"
    click(ask, 325, 72)
    picker = window(title)
    assert not host.calls
    shot(picker, "04-choose")
    key("ctrl+l")
    assert not find("^Workspace .*Missions$") and not host.calls
    key("Return")
    wait(lambda: host.calls == ["ReadMission"], "Mission lookup")
    time.sleep(.35)
    shot(picker, "05-tasks")
    click(picker, 105, 245)
    wait(lambda: len(host.calls) == 4, "ReadReviewedContext")
    time.sleep(.3)
    shot(picker, "06-saved")
    sequence = ["ReadMission", "InspectNative", "ReadContext", "ReadReviewedContext"]
    assert host.calls == sequence, host.calls
    saved = copied(picker, TASK, 530, 315)
    assert all(s in saved for s in [RUN, host.conversation, "-7000\n+9000", "验证记录", "turn:1",
                                    "rev1", "Partial (truncated)"]), saved
    assert draft not in saved
    key("ctrl+End")
    question = "Which boundary cases need another test?"
    click(picker, 415, 595)
    xdo("type", "--clearmodifiers", "--delay", 15, "--", question)
    shot(picker, "07-sources")
    click(picker, 886, 655)
    wait(lambda: not find(title), "Review did not open")
    focus(ask)
    shot(ask, "08-review")
    reviewed = copied(ask, "Question\n", 224, 225)
    assert reviewed == "Question\n" + question + "\n\n" + saved, reviewed
    assert host.calls == sequence
    print("PASS exact saved source identity, notes and partial logs, local draft excluded", flush=True)
    key("ctrl+End")
    click(ask, 453, 586)
    check = ["InspectNative", "ReadReviewedContext"]
    wait(lambda: host.calls == sequence + check, "Recheck before upload")
    time.sleep(.85)
    shot(ask, "09-receipt")
    host.changed = True
    click(ask, 574, 586)
    wait(lambda: host.calls == sequence + check * 2, "Verified receipt and final source check")
    time.sleep(.55)
    shot(ask, "10-stale")
    assert copied(ask, draft, 116, 163) == draft
    assert copied(ask, question, 106, 480) == question
    assert not list((home / "data/temper/materials").glob("*.json"))
    print("PASS offline receipt, changed patch blocked, draft and question preserved", flush=True)
    key("Escape")
    wait(lambda: not find("^Ask Eva$"), "Ask Eva closed")

def run(binary, home, shots, daemon, host):
    repo = Path(host.cwd)
    (home / "runtime").mkdir(mode=0o700)
    (home / "config/temper").mkdir(parents=True)
    (home / "config/gtk-4.0").mkdir()
    (home / "config/gtk-4.0/settings.ini").write_text("[Settings]\ngtk-enable-animations=false\n")
    (home / ".bashrc").write_text('unset HISTFILE\nPS1="demo $ "\ntouch "$HOME/ready"\n')
    enabled = 'true'
    (home / "config/temper/config.toml").write_text(
        'shell = "/bin/bash"\nshow_welcome_on_startup = false\nworkspace_wallpaper = false\n'
        f'wallpaper_animation = false\nnotify_long_blocks = false\nai_enabled = {enabled}\n'
        f'eva_companion_enabled = {enabled}\n[keybindings]\neva_project = "F6"\nask_eva = "F7"\n')
    env = {k: os.environ[k] for k in ("DISPLAY", "XAUTHORITY", "PATH", "LD_LIBRARY_PATH", "XDG_DATA_DIRS")
           if k in os.environ}
    env.update(HOME=str(home), PWD=str(repo), SHELL="/bin/bash", LC_ALL="C.UTF-8", GTK_A11Y="none",
               G_DEBUG="fatal-criticals", GDK_BACKEND="x11", GSK_RENDERER="cairo", GSETTINGS_BACKEND="memory",
               XDG_RUNTIME_DIR=str(home / "runtime"), XDG_CONFIG_HOME=str(home / "config"),
               XDG_DATA_HOME=str(home / "data"), XDG_STATE_HOME=str(home / "state"),
               XDG_CACHE_HOME=str(home / "cache"), GIT_CONFIG_NOSYSTEM="1", GIT_CONFIG_GLOBAL="/dev/null",
               GIT_ATTR_NOSYSTEM="1", GIT_TERMINAL_PROMPT="0", GIT_OPTIONAL_LOCKS="0")

    sock = home / "runtime/eva.sock"
    env.update(EVA_COMPANION_SOCKET=str(sock), XDG_SESSION_ID="test-temper-workspace", **host.env)
    server = sp.Popen([daemon, home / "profile"], env=env, cwd=home, stdout=sp.DEVNULL, stderr=sp.DEVNULL)
    try:
        for _ in range(140):
            if sock.is_socket():
                break
            assert server.poll() is None, "Offline test coordinator exited"
            time.sleep(.05)
        assert sock.is_socket()
        application(binary, home, repo, env, shots, host)
        assert server.poll() is None
    finally:
        if server.poll() is None:
            server.terminate()
            try:
                server.wait(timeout=5)
            except sp.TimeoutExpired:
                server.kill()
                server.wait()


def application(binary, home, repo, env, shots, host):
    reader = tk.Tk()
    reader.withdraw()
    proc = sp.Popen([binary, "--no-restore", "--mode", "block"], cwd=repo, env=env)
    try:
        exercise(proc, home, repo, env, shots, reader, host)
    except Exception:
        if shots:
            sp.run(["import", "-window", "root", shots / "failure.png"], timeout=10)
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
    parser.add_argument("--screenshots", type=Path)
    parser.add_argument("--daemon", type=Path, required=True)
    args = parser.parse_args()
    if not __debug__ or "xvfb-run." not in os.environ.get("XAUTHORITY", ""):
        parser.error("Run using xvfb-run -a -s '-screen 0 1420x850x24' python3")
    if not all(shutil.which(tool) for tool in ("xdotool",)):
        parser.error("xdotool required")
    if args.screenshots:
        if not shutil.which("import"):
            parser.error("ImageMagick is required for --screenshots")
        args.screenshots.mkdir(mode=0o700, parents=True)
    with tempfile.TemporaryDirectory(prefix="temper-review-") as tmp:
        home = Path(tmp).resolve()
        with WorkspaceHost(home) as fake:
            run(args.binary.resolve(strict=True), home, args.screenshots, args.daemon.resolve(strict=True), fake)
