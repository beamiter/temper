#!/usr/bin/env python3
"""Check local verification, task context, recorded review and restoring a task.

xvfb-run -a -s '-screen 0 1420x850x24' python3 tests/live/task_ui.py build/temper

Use --daemon /path/to/jcompaniond to check the offline Eva materials preview.
Requires Git, make, xdotool and python3-tk. Use --screenshots DIR with ImageMagick.
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess as sp
import tempfile
import time
import tkinter as tk


def exercise(proc, home, repo, env, shots, reader):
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

    def count(name):
        marker = home / name
        return marker.read_text().splitlines() if marker.exists() else []

    def counts(checks):
        assert count("commands") == ["adjust"], "The original command did not run exactly once"
        assert count("checks") == ["check"] * checks, "Unexpected verification count"
        assert (repo / "inventory.cfg").read_text() == NEW

    def changes():
        click(queue, -64, 397)
        review = window("^Task changes$")
        patch = copied(review, "+restock_threshold=8")
        assert "-restock_threshold=3" in patch and "inventory.cfg" in patch
        edits = [line for line in patch.splitlines()
                 if line.startswith(("+", "-")) and not line.startswith(("+++", "---"))]
        assert edits == ["-restock_threshold=3", "+restock_threshold=8"], edits
        return review, patch

    def context():
        win = window("^Task context$")
        xdo("windowsize", "--sync", win, 810, 825)
        time.sleep(.2)
        return win

    def close_context():
        assert not find("^Ask Eva$"), "Capturing local evidence opened Eva"
        key("Escape")
        wait(lambda: not find("^Task context$"), "Context did not close")
        assert not any((home / "data/temper/materials").glob("*")), "Local draft was saved"

    main = window("Temper")
    xdo("windowsize", "--sync", main, 1250, 800)
    wait((home / "ready").exists, "Bash startup")
    if "EVA_COMPANION_SOCKET" in env:
        time.sleep(1.5)
        key("F6")
        project = window("^Eva project$")
        xdo("type", "--clearmodifiers", "--delay", 18, "--", "inventory-demo")
        shot(project, "00-project")
        key("Return")
        wait(lambda: not find("^Eva project$"), "Project not assigned")
        focus(main)
        time.sleep(.55)
    else:
        time.sleep(.4)
    key("ctrl+alt+shift+g")
    queue = window("^Agent Workspace")
    click(queue, 122, 134)
    for i, value in enumerate(("Update restock threshold", "make adjust", "make check")):
        if i:
            key("Tab")
        xdo("type", "--clearmodifiers", "--delay", 18, "--", value)
    click(queue, 53, 341)
    click(queue, -120, 396)
    approval = window("^Review task$")
    details = copied(approval, "make check")
    assert "make adjust" in details and str(repo) in details
    click(approval, -80, -32)
    wait(lambda: not find("^Review task$"), "Approval did not close")
    assert not count("commands") and not count("checks") and (repo / "inventory.cfg").read_text() == OLD

    click(queue, -69, 339)
    wait(lambda: count("checks"), "Initial verification")
    time.sleep(.65)
    counts(1)
    shot(queue, "01-verified")
    print("PASS queue started explicitly, original command and check each ran once", flush=True)

    click(queue, 64, 438)
    prompt = window("^Run verification again")
    details = copied(prompt, "make check")
    assert "Check 2" in details and str(repo) in details and "make adjust" not in details
    shot(prompt, "02-confirm-check")
    counts(1)
    click(prompt, -94, -32)
    wait(lambda: not find("^Run verification again"), "Verification prompt did not close")
    wait(lambda: len(count("checks")) >= 2, "Second check did not run")
    time.sleep(.7)
    counts(2)
    shot(queue, "03-verified-again")
    print("PASS Validate and Run verification reran only the verification command", flush=True)

    click(queue, 360, 438)
    draft = context()
    goal = "Keep the reserve unchanged."
    click(draft, 100, 135)
    xdo("type", "--clearmodifiers", "--delay", 18, "--", goal)
    log = copied(draft, "Validation log · Check 2", 300, 455)
    assert "Passed" in log and log.split("\n\n", 1)[1] == "restock_threshold=8\nVerification number 2\n"
    assert log.startswith("Local task   Update restock threshold\nRun   ")
    key("ctrl+End")
    shot(draft, "03a-validation-log")
    close_context()

    review, patch = changes()
    assert "Reviewed     " not in patch
    # Change the file after rendering. Capture must keep the displayed bytes.
    (repo / "inventory.cfg").write_text(NEW.replace("threshold=8", "threshold=9"))
    click(review, -270, 32)
    draft = context()
    assert not find("^Task changes$")
    assert copied(draft, goal, 100, 135) == goal
    if shots:
        click(draft, 300, 455)
        key("ctrl+End")
    diff = copied(draft, "+restock_threshold=8", 300, 635)
    assert diff.split("\n\n", 1)[1] == patch.split("\n\n", 1)[1]
    assert diff.splitlines()[:3] == log.splitlines()[:3]
    key("ctrl+End")
    shot(draft, "03b-context")
    if "EVA_COMPANION_SOCKET" in env:
        assert not find("^Ask Eva$")
        click(draft, -98, -32)
        ask = window("^Ask Eva$")
        time.sleep(.7)
        shot(ask, "03c-materials")
        print("PASS local context copied to Ask Eva", flush=True)
        assert copied(ask, goal, 100, 158) == goal
        question = "Does this patch preserve the reserve?"
        click(ask, 180, 500)
        xdo("type", "--clearmodifiers", "--delay", 18, "--", question)
        shot(ask, "03d-question")
        assert copied(ask, question, 180, 500) == question
        click(ask, 558, 587)  # Review materials. Do not click Prepare or Send.
        shot(ask, "03e-local-review")
        full = copied(ask, "Captured task diff", 250, 210)
        assert "Question\n" + question in full and "Project   inventory-demo" in full
        assert "Goal\n" + goal in full and "1.  Validation log · Check 2" in full
        assert "2.  Captured task diff" in full and log in full and full.endswith(diff)
        key("ctrl+End")
        shot(ask, "03f-reviewed-diff")
        key("Escape")
        wait(lambda: not find("^Ask Eva$"), "Ask Eva did not close")
        focus(draft)
        assert copied(draft, "Validation log", 300, 455) == log
        assert copied(draft, "Snapshot", 300, 635) == diff
        print("PASS the local Eva preview exactly matched the goal, log and patch", flush=True)
    close_context()
    (repo / "inventory.cfg").write_text(NEW)
    counts(2)
    print("PASS local context contains only the latest check and the exact displayed patch", flush=True)

    review, reopened = changes()
    assert reopened == patch, "Capturing the patch changed the review"
    click(review, 26, -32)
    shot(review, "04-review")
    click(review, -58, -32)
    wait(lambda: not find("^Task changes$"), "Complete did not record the acknowledged snapshot")
    focus(queue)
    shot(queue, "05-completed")
    click(queue, 55, 438)
    shot(queue, "06-hidden")
    click(queue, -64, 397)
    assert not find("^Task changes$"), "The hidden card remained actionable"
    click(queue, -352, 34)
    shot(queue, "07-hidden-tasks")
    click(queue, 55, 438)
    shot(queue, "08-restored")
    review, restored = changes()
    match = re.search(r"^Reviewed +([a-f0-9]{64})$", restored, re.M)
    assert match and restored.replace(match.group() + "\n", "") == patch, "Recorded snapshot not preserved"
    assert "Snapshot   " + match.group(1) in diff
    counts(2)
    shot(review, "09-recorded-review")
    key("Escape")
    wait(lambda: not find("^Task changes$"), "Recorded review did not close")
    print("PASS Complete, Hide, Hidden tasks, Restore and the exact reviewed patch", flush=True)

    click(queue, 130, 438)
    draft = context()
    assert copied(draft, goal, 100, 135) == goal
    assert copied(draft, "Validation log", 300, 455) == log
    assert copied(draft, "Snapshot", 300, 635) == diff
    shot(draft, "10-restored-context")
    close_context()
    counts(2)
    print("PASS restored task retains its local goal, check output and patch", flush=True)


OLD = "[inventory]\nrestock_threshold=3\nreserve=2\n"
NEW = OLD.replace("threshold=3", "threshold=8")


def run(binary, home, shots, daemon):
    repo = home / "warehouse"
    repo.mkdir()
    (home / "runtime").mkdir(mode=0o700)
    (home / "config/temper").mkdir(parents=True)
    (home / "config/gtk-4.0").mkdir()
    (home / "config/gtk-4.0/settings.ini").write_text("[Settings]\ngtk-enable-animations=false\n")
    (home / ".bashrc").write_text('unset HISTFILE\nPS1="demo $ "\ntouch "$HOME/ready"\n')
    enabled = 'true' if daemon else 'false'
    (home / "config/temper/config.toml").write_text(
        'shell = "/bin/bash"\nshow_welcome_on_startup = false\nworkspace_wallpaper = false\n'
        f'wallpaper_animation = false\nnotify_long_blocks = false\nai_enabled = {enabled}\n'
        f'eva_companion_enabled = {enabled}\n[keybindings]\neva_project = "F6"\n')
    env = {k: os.environ[k] for k in ("DISPLAY", "XAUTHORITY", "PATH", "LD_LIBRARY_PATH", "XDG_DATA_DIRS")
           if k in os.environ}
    env.update(HOME=str(home), PWD=str(repo), SHELL="/bin/bash", LC_ALL="C.UTF-8", GTK_A11Y="none",
               G_DEBUG="fatal-criticals", GDK_BACKEND="x11", GSK_RENDERER="cairo", GSETTINGS_BACKEND="memory",
               XDG_RUNTIME_DIR=str(home / "runtime"), XDG_CONFIG_HOME=str(home / "config"),
               XDG_DATA_HOME=str(home / "data"), XDG_STATE_HOME=str(home / "state"),
               XDG_CACHE_HOME=str(home / "cache"), GIT_CONFIG_NOSYSTEM="1", GIT_CONFIG_GLOBAL="/dev/null",
               GIT_ATTR_NOSYSTEM="1", GIT_TERMINAL_PROMPT="0", GIT_OPTIONAL_LOCKS="0")

    def git(*args):
        return sp.check_output(["git", "-c", "user.name=Tester", "-c", "user.email=test@example.invalid",
                                *args], env=env, cwd=repo, timeout=10, text=True)

    (repo / "inventory.cfg").write_text(OLD)
    (repo / "Makefile").write_text(
        "adjust:\n"
        "\t@echo adjust >> \"$$HOME/commands\"\n"
        "\t@sed -i 's/^restock_threshold=3$$/restock_threshold=8/' inventory.cfg\n"
        "check:\n"
        "\t@grep -Fx 'restock_threshold=8' inventory.cfg && echo check >> \"$$HOME/checks\"\n"
        "\t@printf 'Verification number ' && grep -c '^check$$' \"$$HOME/checks\"\n"
    )
    git("init", "-q", "-b", "main")
    git("add", "--", "inventory.cfg", "Makefile")
    git("commit", "-qm", "Initial inventory settings")
    initial = git("rev-parse", "HEAD"), git("worktree", "list", "--porcelain")
    if not daemon:
        application(binary, home, repo, env, shots)
        assert initial == (git("rev-parse", "HEAD"), git("worktree", "list", "--porcelain"))
        assert git("status", "--porcelain") == " M inventory.cfg\n"
        return
    sock = home / "runtime/eva.sock"
    env.update(EVA_COMPANION_SOCKET=str(sock), XDG_SESSION_ID="test-temper-task-eva",
               JTERM_WORKSPACE_STATE_DIR=str(home / "workspace"), TMPDIR=str(home))
    server = sp.Popen([daemon, home / "profile"], env=env, cwd=home, stdout=sp.DEVNULL, stderr=sp.DEVNULL)
    try:
        for _ in range(140):
            if sock.is_socket():
                break
            assert server.poll() is None, "Offline test coordinator exited"
            time.sleep(.05)
        assert sock.is_socket()
        application(binary, home, repo, env, shots)
        assert server.poll() is None
        assert initial == (git("rev-parse", "HEAD"), git("worktree", "list", "--porcelain"))
        assert git("status", "--porcelain") == " M inventory.cfg\n"
    finally:
        if server.poll() is None:
            server.terminate()
            try:
                server.wait(timeout=5)
            except sp.TimeoutExpired:
                server.kill()
                server.wait()


def application(binary, home, repo, env, shots):
    reader = tk.Tk()
    reader.withdraw()
    proc = sp.Popen([binary, "--no-restore", "--mode", "block"], cwd=repo, env=env)
    try:
        exercise(proc, home, repo, env, shots, reader)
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
    parser.add_argument("--daemon", type=Path)
    args = parser.parse_args()
    if not __debug__ or "xvfb-run." not in os.environ.get("XAUTHORITY", ""):
        parser.error("Run using xvfb-run -a -s '-screen 0 1420x850x24' python3")
    if not all(shutil.which(tool) for tool in ("git", "make", "xdotool", "sed", "grep")):
        parser.error("Git, make, xdotool, sed and grep required")
    if args.screenshots:
        if not shutil.which("import"):
            parser.error("ImageMagick is required for --screenshots")
        args.screenshots.mkdir(mode=0o700, parents=True)
    with tempfile.TemporaryDirectory(prefix="task-review-") as tmp:
        run(args.binary.resolve(strict=True), Path(tmp).resolve(), args.screenshots,
            args.daemon.resolve(strict=True) if args.daemon else None)
