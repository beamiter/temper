#!/usr/bin/env python3
"""Exercise Git Quick open shortcuts with a local repository and a real Vim 9.1 window.

    xvfb-run -a -s '-screen 0 1420x850x24' python3 tests/live/vim_git.py build/temper

Add --screenshots DIR for PNGs on a private display (requires ImageMagick).
With python3-tk, also check the actual text and read-only behavior of both previews.
"""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess as sp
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
theme = "tokyo-night"
font = "Monospace 12"
"""
VIMRC = r"""
set nocompatible noautoread noswapfile viminfo= nomodeline hidden nostartofline ttimeout ttimeoutlen=50
func! Trace(timer)
    if mode(1) ==# 'n' && filereadable($HOME . '/normal')
        call delete($HOME . '/normal')
    endif
    let rows = []
    for hit in getqflist()
        call add(rows, [fnamemodify(bufname(hit.bufnr), ':p'), hit.lnum, hit.col])
    endfor
    let state = [expand('%:p'), line('.'), col('.'), &modified, rows]
    if state !=# get(g:, 'previous', [])
        call writefile([json_encode(state)], $HOME . '/next')
        call rename($HOME . '/next', $HOME . '/vim.json')
        let g:previous = state
    endif
endfunc
au VimEnter * call timer_start(70, 'Trace', {'repeat': -1})
"""

ORIGINAL = """#include <stdbool.h>

bool needs_restock(int count) {
    const int minimum = 3;
    return count < minimum;
}

int available(int count, int reserved) {
    if (count <= reserved) {
        return 0;
    }
    return count - reserved;
}

bool can_ship(int count, int reserved) {
    const int ready = available(count, reserved);
    const int buffer = 1;
    return ready > buffer;
}
"""
EDITED = ORIGINAL.replace("minimum = 3;", "minimum = 8;  // needle: restock threshold").replace(
    "buffer = 1;", "buffer = 5;  // needle: shipping buffer")
TARGET = "catalog.c"


def exercise(proc, home, project, screenshots):
    def wait(test, reason):
        deadline = time.monotonic() + 9
        while proc.poll() is None and time.monotonic() < deadline:
            if result := test():
                return result
            time.sleep(.06)
        raise AssertionError(f"{reason}, exit={proc.poll()}, Vim={state()!r}")

    def state():
        path = home / "vim.json"
        return json.loads(path.read_text()) if path.exists() else []

    def xdo(*args):
        return sp.check_output(["xdotool", *map(str, args)], text=True, timeout=10).strip()

    def key(*chords):
        for chord in chords:
            xdo("key", "--clearmodifiers", "--delay", "35", chord)
            time.sleep(.16)

    def text(value):
        xdo("type", "--clearmodifiers", "--delay", "23", "--", value)
        time.sleep(.2)

    def visible(title):
        pattern = "Temper" if title == "Temper" else "^" + title + "$"
        found = sp.run(["xdotool", "search", "--onlyvisible", "--all", "--pid", str(proc.pid),
                        "--name", pattern], stdout=sp.PIPE, text=True, timeout=5)
        return found.stdout.splitlines()[0] if found.returncode == 0 else None

    def focus(win):
        xdo("windowfocus", "--sync", win)
        time.sleep(.15)
        assert xdo("getwindowfocus") == win

    def window(title):
        win = wait(lambda: visible(title), f"{title} did not open")
        focus(win)
        return win

    def hidden(title):
        wait(lambda: not visible(title), f"{title} stayed open")

    def snapshot(name):
        if screenshots:
            time.sleep(.25)
            sp.run(["import", "-window", "root", screenshots / (name + ".png")], check=True, timeout=10)

    def editor(line=1):
        focus(main)
        pending = home / "normal"
        pending.touch()
        wait(lambda: not pending.exists(), "Vim did not return to Normal mode")
        wait(lambda: state()[:4] == [str(project / TARGET), line, 1, 0], "Wrong Vim position or modified file")
        time.sleep(.25)  # Let the native channel see the latest Vim snapshot.
        assert xdo("getwindowfocus") == main

    def quick(query, title=None):
        editor()
        key("ctrl+shift+p")
        popup = window("Quick open")
        text(query)
        time.sleep(.65)  # Asynchronous Vim snapshot and local Git reads.
        if not title:
            return popup
        key("Return")
        dialog = window(title)
        hidden("Quick open")
        return dialog

    def preview(win, expected):
        try:
            import tkinter as tk
        except ImportError:
            print("SKIP preview text checks (requires python3-tk)", flush=True)
            return
        reader = tk.Tk()
        reader.withdraw()

        def copy():
            reader.clipboard_clear()
            reader.clipboard_append("empty fixture")
            reader.update()
            key("ctrl+a", "ctrl+c")
            reader.update()
            return reader.clipboard_get(type="UTF8_STRING")

        try:
            geometry = dict(row.split("=", 1) for row in xdo("getwindowgeometry", "--shell", win).splitlines())
            focus(win)
            xdo("mousemove", "--window", win, int(geometry["WIDTH"]) * 3 // 4,
                int(geometry["HEIGHT"]) // 2, "click", 1)
            patch = copy()
            assert all(token in patch for token in expected), f"Unexpected patch: {patch[:600]!r}"
            key("z")  # A writable preview would replace the selection.
            assert copy() == patch, "The patch preview was editable"
        finally:
            reader.destroy()

    main = window("Temper")
    xdo("windowsize", "--sync", main, 1390, 835)
    wait(lambda: state(), "Vim did not load the temporary project")
    assert state()[4] == [], state()

    compare = quick("]main", "Compare Git ref")
    time.sleep(.6)
    snapshot("01-compare-main")
    # This difference exists only between main and the current branch, never in HEAD's local changes.
    preview(compare, ("ABOUT.md", "-Stock policy on main", "+Stock policy on topic"))
    key("Escape")
    hidden("Compare Git ref")
    editor()
    print("PASS ]main compared against the named branch and Escape returned to the original file", flush=True)

    def matches(query):
        expected = [[str(project / TARGET), line, len(value.split(query)[0].encode()) + 1]
                    for line, value in enumerate(EDITED.splitlines(), 1) if query in value]
        assert expected
        wait(lambda: state()[4:] == [expected], f"Unexpected quickfix entries for {query!r}")

    quick("+needle", "Search changed files")
    matches("needle")
    snapshot("02-changed-files")
    key("ctrl+a")
    text("shipping")
    key("Return")
    matches("shipping")  # Editing the query must keep the changed-file scope.
    key("Escape")
    hidden("Search changed files")
    editor()
    print("PASS +needle published only the changed file's quickfix matches, including after a new search",
          flush=True)

    # Simulate a concurrent same-size disk edit without changing Vim's
    # buffer. Neither patch nor source preview may claim a matching hunk.
    target = project / TARGET
    before = target.stat()
    target.write_text(EDITED.replace("minimum = 8", "minimum = 9"))
    os.utime(target, ns=(before.st_atime_ns, before.st_mtime_ns))
    popup = quick("[git")
    key("ctrl+d", "ctrl+Return", "Return")
    time.sleep(.55)
    assert visible("Quick open") == popup and not visible("Git diff") and not visible("Source preview")
    key("Escape")
    hidden("Quick open")
    target.write_text(EDITED)
    os.utime(target, ns=(before.st_atime_ns, before.st_mtime_ns))
    editor()
    print("PASS [git rejected a disk edit that Vim had not loaded", flush=True)

    picker = quick("[git")
    assert visible("Quick open") == picker
    snapshot("03-hunks")
    key("ctrl+Return")
    source = window("Source preview")
    time.sleep(.4)
    preview(source, ("const int minimum = 8;", "return count < minimum;"))
    key("Escape")
    hidden("Source preview")
    assert visible("Quick open") == picker
    focus(picker)
    key("ctrl+d")
    diff = window("Git diff")
    time.sleep(.4)
    snapshot("04-diff")
    preview(diff, ("-    const int minimum = 3;", "+    const int minimum = 8;"))
    key("Escape")
    hidden("Git diff")
    assert visible("Quick open") == picker, "The hunk picker was dismissed or recreated"
    focus(picker)
    key("Down", "Return")
    hidden("Quick open")
    editor(17)  # First changed line in hunk two, not the preceding context.
    snapshot("05-second-hunk")
    assert (project / TARGET).read_text() == EDITED
    print("PASS [git source preview, Ctrl+D, Escape, Down and Enter selected the second hunk's first edit", flush=True)
    text(":qa!")
    key("Return")
    assert proc.wait(timeout=8) == 0


def run(binary, home, screenshots):
    project = home / "project"
    project.mkdir()
    (home / "runtime").mkdir(mode=0o700)
    (home / "config/temper").mkdir(parents=True)
    (home / "config/temper/config.toml").write_text(CONFIG)
    (home / "config/gtk-4.0").mkdir()
    (home / "config/gtk-4.0/settings.ini").write_text("[Settings]\ngtk-enable-animations=false\n")
    (home / ".vimrc").write_text(VIMRC)
    env = {k: os.environ[k] for k in ("DISPLAY", "XAUTHORITY", "PATH", "LD_LIBRARY_PATH",
                                     "VIMRUNTIME", "XDG_DATA_DIRS") if k in os.environ}
    env.update(HOME=str(home), PWD=str(project), SHELL="/bin/bash", LC_ALL="C.UTF-8",
               GTK_A11Y="none", G_DEBUG="fatal-criticals", GDK_BACKEND="x11", GSK_RENDERER="cairo",
               GSETTINGS_BACKEND="memory", XDG_RUNTIME_DIR=str(home / "runtime"),
               XDG_CONFIG_HOME=str(home / "config"), XDG_CACHE_HOME=str(home / "cache"),
               XDG_DATA_HOME=str(home / "data"), XDG_STATE_HOME=str(home / "state"),
               GIT_CONFIG_NOSYSTEM="1", GIT_CONFIG_GLOBAL="/dev/null", GIT_ATTR_NOSYSTEM="1",
               GIT_TERMINAL_PROMPT="0")

    def git(*args):
        return sp.check_output(["git", "-c", "user.name=Tester", "-c", "user.email=test@example.invalid",
                                *args], cwd=project, env=env, text=True, timeout=10)

    (project / TARGET).write_text(ORIGINAL)
    (project / "ABOUT.md").write_text("Stock policy on main\n")
    (project / "unchanged.txt").write_text("needle shipping\n")
    git("init", "-q", "-b", "main")
    git("add", "--", TARGET, "ABOUT.md", "unchanged.txt")
    git("commit", "-qm", "Stock policy")
    git("checkout", "-qb", "topic")
    (project / "ABOUT.md").write_text("Stock policy on topic\nneedle shipping\n")
    git("add", "--", "ABOUT.md")
    git("commit", "-qm", "Update branch policy")
    (project / TARGET).write_text(EDITED)
    before = (git("rev-parse", "HEAD"), git("status", "--porcelain"), git("diff"))
    assert before[1] == " M catalog.c\n" and before[2].count("\n@@ ") == 2
    proc = sp.Popen([binary, "--no-restore", "--ide", project / TARGET], cwd=project, env=env)
    try:
        exercise(proc, home, project, screenshots)
        assert before == (git("rev-parse", "HEAD"), git("status", "--porcelain"), git("diff"))
    except Exception:
        if screenshots:
            sp.run(["import", "-window", "root", screenshots / "failure.png"], timeout=10)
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
        parser.error("Run with xvfb-run -a -s '-screen 0 1420x850x24' python3")
    if not all(shutil.which(tool) for tool in ("vim", "git", "xdotool")):
        parser.error("Vim 9.1, Git and xdotool are required")
    if args.screenshots:
        if not shutil.which("import"):
            parser.error("ImageMagick is required for --screenshots")
        args.screenshots.mkdir(mode=0o700, parents=True)
    with tempfile.TemporaryDirectory(prefix="temper-vim-git-") as tmp:
        run(args.binary.resolve(strict=True), Path(tmp).resolve(), args.screenshots)
