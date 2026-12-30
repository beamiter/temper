#!/usr/bin/env python3
"""Run under a fresh Xvfb display with an isolated Bash and XDG directories.

xvfb-run -a python3 tests/live/private_history.py build/temper
"""
import json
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
    time.sleep(.16)


def exercise(proc, home):
    history = home / "state/temper/history.jsonl"
    exports = home / "data/temper/exports"
    ready = home / "ready"
    # Neither marker matches the credential filters in History::append.
    markers = ("MASK_ALPHA", "MASK_BETA")

    def wait_for(check, description):
        deadline = time.monotonic() + 8
        while proc.poll() is None and time.monotonic() < deadline:
            value = check()
            if value:
                return value
            time.sleep(.05)
        raise AssertionError(f"Waiting for {description} failed, exit={proc.poll()}")

    window = xdo("search", "--sync", "--onlyvisible", "--all", "--pid", proc.pid,
                 "--name", "Temper").splitlines()[0]
    xdo("windowfocus", "--sync", window)

    def is_private():
        return xdo("getwindowname", window).startswith("Private ")

    def open_tab(number):
        if number > 1:
            key("ctrl+shift+t")
        wait_for(lambda: ready.exists() and len(ready.read_text().splitlines()) >= number,
                 f"Bash startup in tab {number}")
        time.sleep(.35)
        assert not is_private(), "A new tab must start public"

    def toggle(enabled):
        key("F4")
        wait_for(lambda: is_private() == enabled, f"private title={enabled}")

    def issue(command):
        xdo("type", "--delay", "13", "--", command)
        key("Return")

    def commands():
        data = history.read_text() if history.exists() else ""
        for marker in markers:
            assert marker not in data, f"{marker} leaked into Temper history"
        return [json.loads(line)["command"] for line in data.splitlines() if line]

    def visible(command):
        issue(command)
        wait_for(lambda: command in commands(), f"public history entry {command!r}")

    def exported():
        return sorted(p for p in exports.glob("*") if p.is_file())

    def palette(shortcut, query):
        key(shortcut)
        dialog = xdo("search", "--sync", "--onlyvisible", "--all", "--pid", proc.pid,
                     "--name", "^Command palette$").splitlines()[0]
        xdo("windowfocus", "--sync", dialog)
        xdo("type", "--delay", 23, "--", query)
        time.sleep(.35)
        return dialog

    def hidden_in_history(marker):
        dialog = palette("ctrl+shift+h", marker)
        key("Return")
        # With no match Enter leaves the palette open. A match would close
        # it and insert the private command into the Shell input line.
        assert dialog in xdo("search", "--onlyvisible", "--pid", proc.pid).splitlines(), "Palette unexpectedly accepted a result"
        key("Escape")
        xdo("windowfocus", "--sync", window)

    def refuse_exports():
        # Leave the mixed tab public. Blocking export only while the tab is
        # currently private would fail here. Exercise both session formats.
        assert not is_private()
        for chord in ("F2", "F3"):
            key(chord)
            assert not exported(), f"{chord} exported a session containing a private command"

    open_tab(1)
    toggle(True)
    issue("echo MASK_ALPHA; echo done > alpha")
    wait_for(lambda: (home / "alpha").exists(), "first private command")
    # The shell marker precedes VTE's deferred snapshot. Keep privacy on
    # until the command has settled, then exercise the public write path.
    time.sleep(.65)
    commands()
    toggle(False)
    visible("echo public_one")
    hidden_in_history(markers[0])
    refuse_exports()
    print("completed private command stayed out of history and exports", flush=True)

    # A separate tab ensures the first private record cannot mask a failure
    # to tag a command that finishes after privacy was switched off.
    open_tab(2)
    toggle(True)
    issue("echo start > running; sleep 2; echo MASK_BETA; echo done > beta")
    wait_for(lambda: (home / "running").exists(), "long private command to start")
    toggle(False)
    assert not (home / "beta").exists(), "Privacy was switched off too late"
    wait_for(lambda: (home / "beta").exists(), "long private command to finish")
    time.sleep(.55)
    commands()
    visible("echo public_two")
    hidden_in_history(markers[1])
    refuse_exports()
    print("in-flight private command stayed out of history and exports", flush=True)

    open_tab(3)
    visible("echo public_three")
    assert not exported(), "A blocked export wrote a delayed file"
    key("F2")
    key("F3")
    files = wait_for(lambda: exported() if len(exported()) >= 2 else None, "public session exports")
    assert len(files) == 2 and {p.suffix for p in files} == {".json", ".md"}, files
    for path in files:
        text = path.read_text()
        assert "echo public_three" in text and not any(m in text for m in markers), path
        if path.suffix == ".json":
            assert [entry["cmd"] for entry in json.loads(text)] == ["echo public_three"]
    # Leave Export pane as JSON highlighted and close that Shell. Enter
    # must never apply the old action to the public tab underneath.
    open_tab(4)
    issue("while [ ! -f finish ]; do sleep .05; done; exit")
    dialog = palette("ctrl+shift+p", "export_session_json")
    (home / "finish").touch()
    time.sleep(1)
    key("Return")
    time.sleep(.35)
    assert exported() == files, "Palette exported the replacement tab"
    assert dialog in xdo("search", "--onlyvisible", "--pid", proc.pid).splitlines(), "Palette unexpectedly accepted a result"
    key("Escape")
    xdo("windowfocus", "--sync", window)
    print("closing the original Shell did not redirect a palette action", flush=True)

    for _ in range(3):
        key("ctrl+shift+w")
    code = proc.wait(timeout=8)
    assert code == 0, code
    assert set(commands()) == {"echo public_one", "echo public_two", "echo public_three"}
    assert exported() == files
    print("public history and both session exports passed")


def main():
    binary = str(Path(sys.argv[1]).resolve())
    with tempfile.TemporaryDirectory(prefix="temper-history-") as temp:
        home = Path(temp)
        (home / "config/temper").mkdir(parents=True)
        (home / "runtime").mkdir(mode=0o700)
        (home / ".bashrc").write_text("unset HISTFILE\nPS1='test $ '\necho ready >> \"$HOME/ready\"\n")
        (home / "config/temper/config.toml").write_text(
            'shell = "/bin/bash"\nshow_welcome_on_startup = false\n'
            'workspace_wallpaper = false\nwallpaper_animation = false\n'
            'notify_long_blocks = false\ncommand_history_enabled = true\n'
            'ai_enabled = false\neva_companion_enabled = false\n'
            '[keybindings]\ntoggle_tab_privacy = "F4"\n'
            'export_session_json = "F2"\nexport_session_markdown = "F3"\n')
        env = {k: os.environ[k] for k in ("DISPLAY", "XAUTHORITY", "PATH", "LD_LIBRARY_PATH", "XDG_DATA_DIRS")
               if k in os.environ}
        env.update(HOME=temp, SHELL="/bin/bash", LC_ALL="C.UTF-8", GTK_A11Y="none",
                   G_DEBUG="fatal-criticals", GDK_BACKEND="x11", GSK_RENDERER="cairo",
                   XDG_RUNTIME_DIR=str(home / "runtime"), XDG_CONFIG_HOME=str(home / "config"),
                   XDG_STATE_HOME=str(home / "state"), XDG_DATA_HOME=str(home / "data"),
                   XDG_CACHE_HOME=str(home / "cache"))
        proc = sp.Popen([binary, "--no-restore", "--mode", "block"], cwd=home, env=env)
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


if __name__ == "__main__":
    main()
