#!/usr/bin/env python3
"""Exercise the real Git changes dialog in a throwaway local repository.

xvfb-run -a -s '-screen 0 1420x850x24' python3 tests/live/git_changes.py build/temper
"""
import os
from pathlib import Path
import subprocess as sp
import sys
import tempfile
import time


def run(*args, check=True):
    result = sp.run(list(map(str, args)), cwd=repo, env=env, stdout=sp.PIPE, text=True,
                    check=check, timeout=10)
    return result.stdout


def git(*args):
    return run("git", *args)


def xdo(*args):
    return run("xdotool", *args)


def key(chord):
    xdo("key", "--clearmodifiers", chord)
    time.sleep(.18)


def focus(window):
    xdo("windowfocus", "--sync", window)
    time.sleep(.08)


def click(window, x, y):
    focus(window)
    fields = xdo("getwindowgeometry", "--shell", window).splitlines()
    size = dict(line.split("=", 1) for line in fields)
    # Action buttons are anchored at the bottom right.
    if x < 0:
        x += int(size["WIDTH"])
    if y < 0:
        y += int(size["HEIGHT"])
    xdo("mousemove", "--window", window, x, y, "click", 1, "mousemove", 1, 1)
    time.sleep(.22)


def wait(check, description):
    deadline = time.monotonic() + 8
    while proc.poll() is None and time.monotonic() < deadline:
        value = check()
        if value:
            return value
        time.sleep(.05)
    raise AssertionError(f"Waiting for {description} failed, exit={proc.poll()}")


def find(title):
    ids = run("xdotool", "search", "--onlyvisible", "--all", "--pid", proc.pid, "--name",
              title, check=False).splitlines()
    return ids[0] if ids else None


def window(title):
    handle = wait(lambda: find(title), title)
    focus(handle)
    time.sleep(.25)
    return handle


def exercise():
    main = window("Temper")
    xdo("windowsize", "--sync", main, 1250, 800)
    wait(lambda: (home / "ready").exists(), "Bash startup")
    time.sleep(.55)
    key("F2")
    changes = window("^Git changes$")

    def select(path):
        click(changes, 112, 81)
        key("ctrl+a")
        xdo("type", "--delay", 18, "--", path)
        key("Return")
        time.sleep(.45)

    def review(action):
        click(changes, -184 if action.endswith("hunk") else -64, -32)
        return window(f"^Confirm {action}$")

    def accept(dialog):
        click(dialog, -66, -32)
        wait(lambda: not find("^Confirm "), "confirmation closed")
        focus(changes)
        time.sleep(.55)

    def verify(expected, description):
        wait(lambda: git("show", ":code.txt") == expected, description)
        assert code.read_text() == edited, f"{description} changed the working file"
        print(description, flush=True)

    select("code.txt")
    review("Stage hunk")
    assert git("show", ":code.txt") == base
    key("Return")
    wait(lambda: not find("^Confirm "), "default cancellation")
    verify(base, "Default action cancels")
    # Click a body line well below the second header. If the old selection
    # survives the click this will apply the first edit instead.
    click(changes, 392, 313)
    accept(review("Stage hunk"))
    verify(partial, "Clicking the second hunk staged only its lines")

    # Two rows now share this path. Enter selects the first (staged) entry.
    select("code.txt")
    accept(review("Unstage hunk"))
    verify(base, "Removed just the staged hunk")
    # The selected path follows the file between the two groups.
    accept(review("Stage file"))
    verify(edited, "Staged the whole file")
    key("F7")
    accept(review("Unstage hunk"))
    verify("changed first line\n" + middle + "last line\n", "F7 selected the second staged hunk")
    accept(review("Unstage file"))
    verify(base, "Unstaged the whole file")

    dialog = review("Stage file")
    code.write_text(edited + "external update\n")
    accept(dialog)
    assert git("show", ":code.txt") == base
    assert code.read_text() == edited + "external update\n"
    code.write_text(edited)
    print("Rejected a stale preview", flush=True)

    key("F5")
    time.sleep(.45)
    select("new.txt")
    click(changes, -184, -32)
    assert not find("^Confirm "), "Untracked file offered partial staging"
    accept(review("Stage file"))
    wait(lambda: git("ls-files", "--", "new.txt") == "new.txt\n", "new file staged")
    accept(review("Unstage file"))
    wait(lambda: not git("ls-files", "--", "new.txt"), "new file unstaged")
    assert (repo / "new.txt").read_text() == "new file\n"
    verify(base, "Untracked file round trip preserved disk and other index entries")
    key("Escape")
    wait(lambda: not find("^Git changes$"), "Git changes closed")
    focus(main)
    key("ctrl+shift+w")
    assert proc.wait(timeout=8) == 0


binary = Path(sys.argv[1]).resolve(strict=True)
with tempfile.TemporaryDirectory(prefix="temper-stage-test-") as temp:
    home = Path(temp)
    repo = home / "worktree"
    repo.mkdir()
    env = {k: os.environ[k] for k in ("DISPLAY", "XAUTHORITY", "PATH", "LD_LIBRARY_PATH", "XDG_DATA_DIRS")
           if k in os.environ}
    env.update(HOME=temp, SHELL="/bin/bash", LC_ALL="C.UTF-8", GTK_A11Y="none",
               G_DEBUG="fatal-criticals", GDK_BACKEND="x11", GSK_RENDERER="cairo",
               XDG_RUNTIME_DIR=str(home / "runtime"), XDG_CONFIG_HOME=str(home / "config"),
               XDG_DATA_HOME=str(home / "data"), XDG_STATE_HOME=str(home / "state"),
               XDG_CACHE_HOME=str(home / "cache"), GIT_CONFIG_NOSYSTEM="1", GIT_CONFIG_GLOBAL="/dev/null",
               GIT_TERMINAL_PROMPT="0", GIT_OPTIONAL_LOCKS="0")
    (home / "runtime").mkdir(mode=0o700)
    (home / "config/temper").mkdir(parents=True)
    (home / ".bashrc").write_text('unset HISTFILE\nPS1="demo $ "\ntouch "$HOME/ready"\n')
    (home / "config/temper/config.toml").write_text(
        'shell = "/bin/bash"\nshow_welcome_on_startup = false\nworkspace_wallpaper = false\n'
        'wallpaper_animation = false\nnotify_long_blocks = false\nai_enabled = false\n'
        'eva_companion_enabled = false\n[keybindings]\nopen_git_changes = "F2"\n')
    git("init", "-q", "-b", "review")
    code = repo / "code.txt"
    middle = "".join(f"line {number}\n" for number in range(2, 24))
    base = "first line\n" + middle + "last line\n"
    edited = "changed first line\n" + middle + "changed last line\n"
    partial = "first line\n" + middle + "changed last line\n"
    code.write_text(base)
    git("add", "code.txt")
    git("-c", "user.name=Fixture", "-c", "user.email=test@example.invalid", "commit", "-qm", "fixture")
    code.write_text(edited)
    (repo / "new.txt").write_text("new file\n")
    proc = sp.Popen([str(binary), "--no-restore", "--mode", "block"], env=env, cwd=repo)
    try:
        exercise()
    finally:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=4)
            except sp.TimeoutExpired:
                proc.kill()
                proc.wait()
