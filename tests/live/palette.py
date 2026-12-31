#!/usr/bin/env python3
"""Real command-palette test in an isolated Bash.
xvfb-run -a python3 -B tests/live/palette.py build/temper
"""
import argparse
import os
from pathlib import Path
import subprocess as sp
import tempfile
import time


def exercise(proc, home, screenshots):
    def xdo(*args):
        return sp.check_output(["xdotool", *map(str, args)], text=True, timeout=12).strip()

    def key(name):
        xdo("key", "--clearmodifiers", name)
        time.sleep(.14)

    def wait(fn, label):
        deadline = time.monotonic() + 12
        while time.monotonic() < deadline and proc.poll() is None:
            if value := fn():
                return value
            time.sleep(.06)
        raise AssertionError(f"Timed out on {label}, exit {proc.poll()}")

    def find(title):
        args = ["xdotool", "search", "--onlyvisible", "--all", "--pid", str(proc.pid), "--name", title]
        return sp.run(args, stdout=sp.PIPE, text=True, timeout=10).stdout.splitlines()

    def focus(title):
        win = wait(lambda: find(title), title)[0]
        xdo("windowfocus", "--sync", win)
        time.sleep(.16)
        return win

    def shot(win, name):
        if screenshots:
            sp.run(["import", "-window", win, screenshots / (name + ".png")], check=True, timeout=10)

    def type_text(value):
        xdo("type", "--clearmodifiers", "--delay", 16, "--", value)
        time.sleep(.28)

    def palette(query):
        focus("Temper")
        key("ctrl+shift+p")
        win = focus("^Command palette$")
        type_text(query)
        time.sleep(.48)
        return win

    def choose():
        key("Return")
        wait(lambda: not find("^Command palette$"), "palette close")

    def read_line(expected):
        focus("Temper")
        result = home / "line"
        result.unlink(missing_ok=True)
        key("ctrl+x")
        key("x")
        wait(result.is_file, "Bash readline probe")
        assert result.read_text() == expected, (result.read_text(), expected)
        assert not (home / "ran").exists()

    window = focus("Temper")
    wait((home / "ready").is_file, "Bash startup")
    time.sleep(.45)
    marker = "wftestviolet"
    cmd = "echo " + marker
    type_text(cmd)
    key("Return")
    history = home / "state/temper/history.jsonl"
    wait(lambda: history.exists() and cmd in history.read_text(), "public history")
    time.sleep(.35)

    mixed = palette(marker)
    shot(mixed, "01-mixed")
    key("Down")
    key("Down")
    choose()
    read_line(cmd)
    print("PASS plain tag search lists both workflows before the history match", flush=True)
    palette(":" + marker)
    choose()
    read_line("echo selected > ran")
    print("PASS zero-argument workflow inserted without execution", flush=True)
    palette(":" + marker)
    key("Down")
    choose()
    form = focus("^Inspect inventory$")
    shot(form, "02-missing")
    key("Return")
    assert find("^Inspect inventory$"), "Missing argument accepted"
    type_text("reserve")
    shot(form, "03-preview")
    key("Return")
    wait(lambda: not find("^Inspect inventory$"), "argument preview close")
    read_line("echo reserve > ran")
    print("PASS selected argument form, required field, and nonexecuting insert", flush=True)
    for query in [">" + marker, ":missing-" + marker]:
        palette(query)
        if query.startswith(">"):
            key("Return")
            assert find("^Command palette$"), "Action-only filter exposed other results"
        key("Escape")
    palette("@" + marker)
    choose()
    read_line(cmd)
    xdo("windowfocus", "--sync", window)
    key("F4")
    wait(lambda: xdo("getwindowname", window).startswith("Private "), "private tab")
    for query in [marker, ":" + marker, "@" + marker]:
        palette(query)
        key("Return")
        assert find("^Command palette$"), "Private tab exposed workflow or history"
        key("Escape")
    read_line("")
    print("PASS action-only, history-only and private filters", flush=True)


def run(binary, home, screenshots):
    conf = home / "config/temper"
    workflows = conf / "workflows"
    workflows.mkdir(parents=True)
    (home / "runtime").mkdir(mode=0o700)
    (home / ".bashrc").write_text(
        "unset HISTFILE\nPS1='test $ '\n"
        'probe() { printf %s "$READLINE_LINE" > "$HOME/line"; READLINE_LINE=""; READLINE_POINT=0; }\n'
        "bind -x '\"\\C-xx\":probe'\ntouch \"$HOME/ready\"\n")
    (conf / "config.toml").write_text(
        'shell="/bin/bash"\nshow_welcome_on_startup=false\nworkspace_wallpaper=false\n'
        'wallpaper_animation=false\ncommand_history_enabled=true\neva_companion_enabled=false\n'
        '[keybindings]\ntoggle_tab_privacy="F4"\n')
    (workflows / "a.toml").write_text(
        'name="Check stock"\ntags=["wftestviolet"]\ncommand="echo selected > ran"\n')
    (workflows / "b.toml").write_text(
        'name="Inspect inventory"\ntags=["wftestviolet"]\ncommand="echo {section} > ran"\n'
        '[[args]]\nname="section"\n')
    env = {k: os.environ[k] for k in ("DISPLAY", "XAUTHORITY", "PATH", "LD_LIBRARY_PATH", "XDG_DATA_DIRS")
           if k in os.environ}
    env.update(HOME=str(home), SHELL="/bin/bash", LC_ALL="C.UTF-8", GTK_A11Y="none",
               G_DEBUG="fatal-criticals", GDK_BACKEND="x11", GSK_RENDERER="cairo",
               XDG_RUNTIME_DIR=str(home / "runtime"), XDG_CONFIG_HOME=str(home / "config"),
               XDG_STATE_HOME=str(home / "state"), XDG_DATA_HOME=str(home / "data"),
               XDG_CACHE_HOME=str(home / "cache"))
    proc = sp.Popen([binary, "--no-restore", "--mode", "block"], cwd=home, env=env)
    try:
        exercise(proc, home, screenshots)
    except Exception:
        if screenshots:
            sp.run(["import", "-window", "root", screenshots / "error.png"], timeout=10)
        raise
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
    parser.add_argument("--screenshots", type=Path)
    args = parser.parse_args()
    if not __debug__ or "xvfb-run." not in os.environ.get("XAUTHORITY", ""):
        parser.error("Run under xvfb-run -a with Python assertions enabled")
    if args.screenshots:
        args.screenshots.mkdir(mode=0o700, parents=True)
    with tempfile.TemporaryDirectory(prefix="temper-palette-") as home:
        run(args.binary.resolve(strict=True), Path(home), args.screenshots)
