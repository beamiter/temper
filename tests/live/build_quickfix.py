#!/usr/bin/env python3
"""Exercise explicit build import, Quick open and :colder with a real Vim 9.

    xvfb-run -a -s '-screen 0 1420x850x24' python3 tests/live/build_quickfix.py build/temper

Pass an optional PNG output path to capture the build dialog with ImageMagick.
"""
import json
import os
from pathlib import Path
import shutil
import subprocess as sp
import sys
import tempfile
import time


CONFIG = """
shell = "/bin/bash"
show_welcome_on_startup = false
workspace_wallpaper = false
wallpaper_animation = false
command_history_enabled = false
eva_companion_enabled = false
ai_enabled = false
sidebar_visible = false
"""
# Inspect the active list while the build window owns focus. Injecting a Vim
# command here could change the navigation ticket held by the build dialog.
VIMRC = r"""
set nocompatible noswapfile viminfo= nomodeline hidden nostartofline ttimeout ttimeoutlen=50
func! Report(timer)
    if mode(1) !=# 'n' || !filereadable($HOME . '/report')
        return
    endif
    let qf = getqflist({'id': 0, 'idx': 0, 'title': 0, 'changedtick': 0, 'items': 0})
    let qf.items = map(qf.items, {_, v -> [fnamemodify(bufname(v.bufnr), ':p'), v.lnum, v.col, v.text]})
    let state = {'file': expand('%:p'), 'line': line('.'), 'col': col('.'), 'qf': qf}
    call writefile([json_encode(state)], $HOME . '/writing')
    call rename($HOME . '/writing', $HOME . '/state.json')
    call delete($HOME . '/report')
endfunc

func! Setup()
    let old = {'filename': 'start.txt', 'lnum': 1, 'col': 2, 'text': 'existing entry'}
    call setqflist([], ' ', {'title': 'Previous list', 'items': [old]})
    call timer_start(50, 'Report', {'repeat': -1})
endfunc
au VimEnter * call Setup()
"""

# Use make with reproducible compiler-style diagnostics, independent of the
# compiler version or locale. An in-project symlink must not reach quickfix.
MAKEFILE = r"""all:
	@printf 'src/start.cpp:1: warning: unused variable\n'
	@printf 'src/alias.cpp:2:1: error: skip symlink\n'
	@printf 'src/logic file.cpp:2:11: error: missing was not declared\n' >&2
	@echo ran >> build-marker
	@false
"""


def exercise(proc, home, project, screenshot):
    def wait(test, message):
        deadline = time.monotonic() + 10
        while proc.poll() is None and time.monotonic() < deadline:
            if result := test():
                return result
            time.sleep(.05)
        raise AssertionError(f"{message}, exit={proc.poll()}")

    def xdo(*args):
        return sp.check_output(["xdotool", *map(str, args)], text=True, timeout=10).strip()

    def visible(name):
        result = sp.run(["xdotool", "search", "--onlyvisible", "--all", "--pid", str(proc.pid),
                         "--name", name], text=True, stdout=sp.PIPE, timeout=5)
        return result.stdout.splitlines()[0] if result.returncode == 0 else None

    def focus(win):
        xdo("windowfocus", "--sync", win)
        time.sleep(.2)

    def key(keys):
        xdo("key", "--clearmodifiers", "--delay", 35, keys)
        time.sleep(.2)

    def enter(text):
        xdo("type", "--clearmodifiers", "--delay", 20, "--", text)
        time.sleep(.7)
        key("Return")

    def state():
        marker = home / "report"
        marker.touch()
        wait(lambda: not marker.exists(), "No fresh Vim Normal-mode snapshot")
        return json.loads((home / "state.json").read_text())

    main = wait(lambda: visible("Temper"), "Missing editor")
    xdo("windowsize", "--sync", main, 1390, 835)
    focus(main)
    initial = state()
    assert initial["file"] == str(project / "start.txt"), initial
    old = initial["qf"]
    assert old["title"] == "Previous list" and old["items"] == [
        [str(project / "start.txt"), 1, 2, "existing entry"]], old
    time.sleep(.85)  # Let the Vim channel observe the fixture's initial position.
    key("ctrl+shift+b")
    build = wait(lambda: visible("^Build project$"), "Missing build dialog")
    focus(build)
    ran = project / "build-marker"
    assert not ran.exists() and state() == initial, "Opening the dialog ran make or changed Vim"
    key("F5")
    wait(ran.exists, "F5 did not run make")
    time.sleep(.7)  # Allow the GTK pipe monitor to drain and reap make.
    assert ran.read_text() == "ran\n" and state() == initial, "Build replaced the original list"
    print("PASS build ran once without changing the current quickfix list", flush=True)

    if screenshot:
        sp.run(["import", "-window", build, str(screenshot)], check=True, timeout=10)
    # Send to quickfix sits above the fixed-height diagnostics list.
    rect = dict(line.split("=", 1) for line in xdo("getwindowgeometry", "--shell", build).splitlines())
    xdo("mousemove", "--window", build, int(rect["WIDTH"]) - 95, int(rect["HEIGHT"]) - 149, "click", 1)
    wait(lambda: not visible("^Build project$"), "Send to quickfix did not close the build dialog")
    focus(main)
    current = wait(lambda: (s if (s := state())["qf"]["id"] != old["id"] else None),
                   "Vim did not create a new quickfix list")
    qf = current["qf"]
    assert current["file"] == initial["file"] and qf["title"] == "Temper build", current
    target = str(project / "src/logic file.cpp")
    assert qf["items"] == [
        [str(project / "src/start.cpp"), 1, 1, "warning: unused variable"],
        [target, 2, 11, "error: missing was not declared"],
    ], qf
    print("PASS explicit import created Temper build with two safe diagnostics", flush=True)

    time.sleep(.45)
    key("ctrl+shift+p")
    picker = wait(lambda: visible("^Quick open$"), "Missing Quick open")
    focus(picker)
    enter("&error")
    wait(lambda: not visible("^Quick open$"), "Quick open did not accept &error")
    focus(main)
    jumped = wait(lambda: (s if (s := state())["file"] == target else None), "No quickfix jump")
    assert (jumped["line"], jumped["col"]) == (2, 11), jumped
    assert jumped["qf"]["id"] == qf["id"] and jumped["qf"]["idx"] == 2, jumped
    enter(":colder")
    restored = state()
    assert restored["qf"] == old, restored
    print("PASS &error jumped to item 2 at 2:11 and :colder restored the original list", flush=True)
    enter(":qa!")
    assert proc.wait(timeout=8) == 0


def run(binary, home, screenshot):
    project = home / "project"
    (project / "src").mkdir(parents=True)
    (home / "runtime").mkdir(mode=0o700)
    (home / "config/temper").mkdir(parents=True)
    (home / "config/temper/config.toml").write_text(CONFIG)
    (home / "config/gtk-4.0").mkdir()
    (home / "config/gtk-4.0/settings.ini").write_text("[Settings]\ngtk-enable-animations=false\n")
    (home / ".vimrc").write_text(VIMRC)
    (project / "start.txt").write_text("initial selection\n")
    (project / "Makefile").write_text(MAKEFILE)
    (project / "src/start.cpp").write_text("int unused;\n")
    (project / "src/logic file.cpp").write_text("int compute() {\n   return missing;\n}\n")
    (project / "src/alias.cpp").symlink_to("logic file.cpp")
    env = {k: os.environ[k] for k in ("DISPLAY", "XAUTHORITY", "PATH", "LD_LIBRARY_PATH",
                                     "VIMRUNTIME", "XDG_DATA_DIRS") if k in os.environ}
    env.update(HOME=str(home), PWD=str(project), SHELL="/bin/bash", LC_ALL="C.UTF-8",
               GTK_A11Y="none", G_DEBUG="fatal-criticals", GDK_BACKEND="x11", GSK_RENDERER="cairo",
               GSETTINGS_BACKEND="memory", XDG_RUNTIME_DIR=str(home / "runtime"),
               XDG_CONFIG_HOME=str(home / "config"), XDG_CACHE_HOME=str(home / "cache"),
               XDG_DATA_HOME=str(home / "data"), XDG_STATE_HOME=str(home / "state"))
    proc = sp.Popen([binary, "--no-restore", "--ide", project / "start.txt"], cwd=project, env=env)
    try:
        exercise(proc, home, project, screenshot)
    finally:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=4)
            except sp.TimeoutExpired:
                proc.kill()
                proc.wait()


if __name__ == "__main__":
    if len(sys.argv) not in (2, 3) or "xvfb-run." not in os.environ.get("XAUTHORITY", ""):
        raise SystemExit("Usage: xvfb-run -a -s '-screen 0 1420x850x24' "
                         "python3 tests/live/build_quickfix.py build/temper [output.png]")
    if not all(shutil.which(name) for name in ("vim", "xdotool", "make")):
        raise SystemExit("Vim 9, make and xdotool are required")
    with tempfile.TemporaryDirectory(prefix="temper-build-quickfix-") as tmp:
        run(Path(sys.argv[1]).resolve(strict=True), Path(tmp).resolve(),
            Path(sys.argv[2]).resolve() if len(sys.argv) == 3 else None)
