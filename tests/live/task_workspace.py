#!/usr/bin/env python3
"""Exercise task approval, Git worktree creation, verification and reopening in a throwaway local repository.

xvfb-run -a -s '-screen 0 1420x850x24' python3 tests/live/task_workspace.py build/temper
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
    deadline = time.monotonic() + 14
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
    time.sleep(.45)
    key("ctrl+alt+shift+g")
    q = window("^Agent Workspace")
    click(q, 122, 134)
    xdo("type", "--delay", 18, "--", "Fix addition in main.cpp")
    key("Tab")
    xdo("type", "--delay", 18, "--", "make fix")
    key("Tab")
    xdo("type", "--delay", 18, "--", "make check")
    click(q, 31, 263)
    click(q, 53, 341)
    time.sleep(.45)
    click(q, -120, 396)
    review = window("^Review task$")
    initial = git("worktree", "list", "--porcelain")
    time.sleep(.6)
    click(review, -80, -32)
    wait(lambda: not find("^Review task$"), "approval")
    focus(q)
    assert git("worktree", "list", "--porcelain") == initial
    assert not (home / "verified").exists()
    click(q, -69, 339)
    result = home / "verified"
    wait(result.exists, "command and check")
    time.sleep(.65)
    tree = Path(result.read_text().strip())
    assert tree != repo and (tree / "result.txt").read_text() == "done\n"
    assert git("show", ":main.cpp").find("a - b") > 0
    assert "b - a" in (repo / "main.cpp").read_text()
    assert not (repo / "result.txt").exists() and not (tree / "scratch").exists()
    print("Task and verification ran only in", tree, flush=True)
    click(q, -188, 397)
    window("^Task changes$")
    key("Escape")
    focus(q)
    key("Escape")
    wait(lambda: not find("^Agent Workspace"), "close queue")
    focus(main)
    key("ctrl+alt+shift+g")
    restored = window("^Agent Workspace")
    time.sleep(.6)
    click(restored, -210, 34)
    trees = window("^Task worktrees$")
    time.sleep(.6)
    click(trees, -90, 140)
    wait(lambda: str(tree) in (home / "opened").read_text().splitlines(), "retained worktree terminal")
    print("Reopened retained worktree in terminal", flush=True)


binary = Path(sys.argv[1]).resolve(strict=True)
with tempfile.TemporaryDirectory(prefix="temper-worktree-") as temp:
    home = Path(temp)
    repo = home / "project"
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
    (home / ".bashrc").write_text('unset HISTFILE\nPS1="demo $ "\npwd -P >> "$HOME/opened"\ntouch "$HOME/ready"\n')
    (home / "config/temper/config.toml").write_text(
        'shell = "/bin/bash"\nshow_welcome_on_startup = false\nworkspace_wallpaper = false\n'
        'wallpaper_animation = false\nnotify_long_blocks = false\nai_enabled = false\n'
        'eva_companion_enabled = false\n')
    git("init", "-q", "-b", "review")
    git("config", "user.name", "Fixture")
    git("config", "user.email", "fixture@example.invalid")
    (repo / "main.cpp").write_text("int add(int a, int b) { return a - b; }\n")
    (repo / "Makefile").write_text(
        "fix:\n"
        "\t@sed -i 's/a - b/a + b/' main.cpp\n"
        "\t@git add main.cpp && git commit -qm fix\n"
        "\t@echo done > result.txt\n"
        "check:\n"
        "\t@grep -F 'a + b' main.cpp && test -e result.txt && pwd -P > \"$$HOME/verified\"\n"
    )
    git("add", "main.cpp", "Makefile")
    git("commit", "-qm", "initial")
    (repo / "main.cpp").write_text("int add(int a, int b) { return b - a; }\n")
    (repo / "scratch").write_text("local only\n")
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
