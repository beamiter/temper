#!/usr/bin/env python3
"""xvfb-run -a python3 tests/live/private_duplicate.py build/temper

Use an isolated X11 display, Bash and xdotool. No user files are read.
"""
from configparser import ConfigParser
import os
from pathlib import Path
import subprocess as sp
import sys
import tempfile
import time


def xdo(*args):
    return sp.check_output(["xdotool", *map(str, args)], text=True, timeout=10)


def key(name):
    xdo("key", "--clearmodifiers", name)
    time.sleep(.2)


def exercise(proc, home):
    state = home / "state/temper"
    history = state / "history.jsonl"
    public = home / "public"
    secret = home / "PRIVATE_CWD"
    secret.mkdir()

    def wait(check, what):
        deadline = time.monotonic() + 8
        while proc.poll() is None and time.monotonic() < deadline:
            result = check()
            if result:
                return result
            time.sleep(.05)
        raise AssertionError(f"Missing {what}, exit={proc.poll()}")

    def focus(title):
        xid = xdo("search", "--sync", "--onlyvisible", "--all", "--pid", proc.pid,
                  "--name", title).splitlines()[0]
        xdo("windowfocus", "--sync", xid)
        return xid

    window = focus("Temper")

    def title(expected):
        wait(lambda: xdo("getwindowname", window).startswith(expected + " "), expected)

    def issue(text):
        xdo("type", "--delay", 13, "--", text)
        key("Return")

    def dialog(shortcut, name, text):
        key(shortcut)
        focus(f"^{name}$")
        issue(text)
        xdo("windowfocus", "--sync", window)

    def shell(count, cwd):
        log = home / "shells"
        wait(lambda: log.exists() and len(log.read_text().splitlines()) >= count, f"Bash #{count}")
        rows = [line.split("\t") for line in log.read_text().splitlines()]
        assert len(rows) == len({pid for pid, path in rows}) == count, rows
        assert rows[-1][1] == str(cwd), rows
        time.sleep(.35)

    def snapshot(count):
        files = list((state / "windows").glob("*.ini"))
        if not files:
            return None
        assert len(files) == 1
        data = files[0].read_text()
        for marker in ("PRIVATE_CWD", "PRIVATE_COPY", "HiddenName"):
            assert marker not in data and marker not in history.read_text(), marker
        ini = ConfigParser(interpolation=None)
        ini.read_string(data)
        assert ini.get("Node 1", "cwd") == str(public)
        return ini if ini.getint("Window", "tabs") == count else None

    shell(1, public)
    dialog("F3", "Rename tab", "PublicName")
    title("PublicName")
    issue("echo public_control")
    wait(lambda: history.exists() and "public_control" in history.read_text(), "public history")
    key("F6")  # Different mode from the first tab.
    shell(2, public)
    key("F4")
    title("Private")
    dialog("F3", "Rename tab", "HiddenName")
    issue('cd "$HOME/PRIVATE_CWD"; echo $$ >> once; while [ ! -f done ]; do sleep .1; done')
    wait(lambda: (secret / "once").exists(), "private source command")
    wait(lambda: snapshot(1), "private source omitted from layout")
    dialog("ctrl+shift+p", "Command palette", "duplicate_tab")
    shell(3, secret)
    title("Private")
    issue('echo PRIVATE_COPY > marker; cd "$HOME"')
    wait(lambda: (secret / "marker").exists(), "private copy command")
    time.sleep(.7)  # Let the command complete and the window snapshot tick.
    assert (secret / "marker").read_text() == "PRIVATE_COPY\n"
    assert len((secret / "once").read_text().splitlines()) == 1
    assert snapshot(1)
    print("PASS independent private shell, no replay or private history/layout", flush=True)

    # The first tab is in the background. Its menu must not duplicate the
    # selected private tab or expose that tab's title or directory.
    xdo("mousemove", "--window", window, 74, 70)
    xdo("click", 3)
    time.sleep(.35)
    key("Escape")
    issue("echo cancel > menu_focus")
    wait(lambda: (home / "menu_focus").exists(), "keyboard focus after Escape")
    time.sleep(.8)  # Finish the deferred Block layout before opening the next menu.
    xdo("mousemove", "--window", window, 74, 70)
    xdo("click", 3)
    time.sleep(.35)
    key("Return")
    shell(4, public)
    title("PublicName")
    layout = wait(lambda: snapshot(2), "only public tabs saved")
    assert layout.get("Tab 2", "name") == "PublicName"
    assert layout.get("Node 2", "type") == "unified"
    assert layout.get("Node 2", "cwd") == str(public)
    key("ctrl+Page_Up")
    title("Private")
    key("F4")
    title("HiddenName")
    layout.read(next((state / "windows").glob("*.ini")))
    assert layout.getint("Window", "tabs") == 3
    assert layout.get("Tab 2", "name") == "HiddenName"
    assert layout.get("Node 2", "type") == "block" and layout.get("Node 2", "cwd") == str(home)
    key("ctrl+Page_Up")
    title("Private")
    (secret / "done").touch()
    time.sleep(.7)
    for _ in range(4):
        key("ctrl+shift+w")
    assert proc.wait(timeout=8) == 0
    assert "PRIVATE_COPY" not in history.read_text() and "PRIVATE_CWD" not in history.read_text()
    print("PASS background menu and independent privacy, title and mode")


with tempfile.TemporaryDirectory(prefix="temper-duplicate-") as tmp:
    home = Path(tmp)
    (home / "public").mkdir()
    (home / "config/temper").mkdir(parents=True)
    (home / "runtime").mkdir(mode=0o700)
    (home / ".bashrc").write_text(
        'unset HISTFILE\nPS1="test $ "\nprintf "%s\\t%s\\n" "$$" "$PWD" >> "$HOME/shells"\n')
    (home / "config/temper/config.toml").write_text(
        'shell = "/bin/bash"\nshow_welcome_on_startup = false\ntab_placement = "top"\n'
        'workspace_wallpaper = false\nwallpaper_animation = false\nnotify_long_blocks = false\n'
        'command_history_enabled = true\nai_enabled = false\neva_companion_enabled = false\n'
        '[keybindings]\nrename_tab = "F3"\ntoggle_tab_privacy = "F4"\nnew_block_tab = "F6"\n')
    env = {k: os.environ[k] for k in ("DISPLAY", "XAUTHORITY", "PATH", "LD_LIBRARY_PATH", "XDG_DATA_DIRS")
           if k in os.environ}
    env.update(HOME=tmp, SHELL="/bin/bash", LC_ALL="C.UTF-8", GTK_A11Y="none",
               G_DEBUG="fatal-criticals", GDK_BACKEND="x11", GSK_RENDERER="cairo",
               XDG_RUNTIME_DIR=str(home / "runtime"), XDG_CONFIG_HOME=str(home / "config"),
               XDG_STATE_HOME=str(home / "state"), XDG_DATA_HOME=str(home / "data"),
               XDG_CACHE_HOME=str(home / "cache"))
    proc = sp.Popen([str(Path(sys.argv[1]).resolve()), "--no-restore", "--mode", "unified"],
                    cwd=home / "public", env=env)
    try:
        exercise(proc, home)
    finally:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=4)
            except sp.TimeoutExpired:
                proc.kill()
                proc.wait()
