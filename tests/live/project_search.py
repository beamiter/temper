#!/usr/bin/env python3
"""Exercise Quick open and project search in a real Vim 9.1 session.

xvfb-run -a -s '-screen 0 1420x850x24' python3 tests/live/project_search.py build/temper
With python3-tk, also inspect Git history's filter and selected patch on this private display.
"""
import os
from pathlib import Path
import shutil
import subprocess as sp
import sys
import tempfile
import time


SPECIAL = "odd file #%'[x]|v.rs"
VIMRC = r"""
set nocompatible noswapfile viminfo= noshowmode hidden
func! Trace(timer)
    if mode() ==# 'n' && filereadable($HOME . '/await-normal')
        call delete($HOME . '/await-normal')
    endif
    let pos = [expand('%:p'), string(line('.')), string(col('.')), string(&modified)]
    if pos !=# get(g:, 'last_position', [])
        call writefile(pos, $HOME . '/next')
        call rename($HOME . '/next', $HOME . '/position')
        let g:last_position = pos
    endif
    let hits = getqflist()
    let active = getqflist({'id': 0}).id
    if !empty(hits) && get(g:, 'recorded_hits', 0) != active
        let rows = []
        for hit in hits
            call add(rows, fnamemodify(bufname(hit.bufnr), ':p') . ':' . hit.lnum . ':' . hit.col)
        endfor
        call writefile(rows, $HOME . '/next')
        call rename($HOME . '/next', $HOME . '/matches')
        let g:recorded_hits = active
    endif
endfunc
au VimEnter * call timer_start(100, 'Trace', {'repeat': -1})
"""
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
[keybindings]
toggle_tab_privacy = "F4"
"""


def check_history_text(history, key, click):
    try:
        import tkinter as tk
    except ImportError:
        print("SKIP reading Git history text (requires python3-tk)", flush=True)
        return
    reader = tk.Tk()
    reader.withdraw()

    def selection():
        reader.clipboard_clear()
        reader.clipboard_append("not copied")
        reader.update()
        key("ctrl+c")
        reader.update()  # Process the X11 clipboard ownership change before reading.
        return reader.clipboard_get(type="UTF8_STRING")

    try:
        key("ctrl+f")
        assert selection() == "fix", "The Quick open query did not reach Git history"
        click(history, 680, 380)  # Read-only patch viewer.
        key("ctrl+a")
        patch = selection()
        assert "b/start.txt" in patch and "+first line" in patch, "Expected the older matching commit"
        print("PASS prefilled Git query and patch of the matching non-HEAD commit", flush=True)
    finally:
        reader.destroy()


def check(proc, home, work):
    def xdo(*args):
        return sp.check_output(["xdotool", *map(str, args)], text=True, timeout=12).strip()

    def focus(win):
        xdo("windowfocus", "--sync", win)
        time.sleep(.15)

    def window(title):
        win = xdo("search", "--sync", "--onlyvisible", "--all", "--pid", proc.pid,
                  "--name", title).splitlines()[0]
        focus(win)
        return win

    def hidden(title):
        result = sp.run(["xdotool", "search", "--onlyvisible", "--all", "--pid", str(proc.pid),
                         "--name", title], stdout=sp.PIPE, timeout=5)
        assert proc.poll() is None and result.returncode == 1 and not result.stdout, f"Still open: {title}"

    def key(*chords):
        for chord in chords:
            xdo("key", "--clearmodifiers", "--delay", 35, chord)
            time.sleep(.2)

    def text(value):
        xdo("type", "--clearmodifiers", "--delay", 16, "--", value)
        time.sleep(.22)

    def click(win, x, y):
        xdo("mousemove", "--window", win, x, y, "click", 1)
        time.sleep(.2)

    def expect(name, line, column):
        path = home / "position"
        expected = [str(work / name), str(line), str(column), "0"]
        deadline = time.monotonic() + 8
        actual = None
        while proc.poll() is None and time.monotonic() < deadline:
            if path.exists():
                actual = path.read_text().splitlines()
                if actual == expected:
                    # Let the native navigation channel observe the new Vim context.
                    time.sleep(.85)
                    return
            time.sleep(.05)
        raise AssertionError(f"Expected {expected!r}, got {actual!r}, exit={proc.poll()}")

    def editor():
        # A matching position can be left over from before a modal was shown.
        # Wait for a fresh Normal-mode tick after returning X focus to Vim.
        focus(main)
        pending = home / "await-normal"
        pending.touch()
        deadline = time.monotonic() + 5
        while pending.exists() and proc.poll() is None and time.monotonic() < deadline:
            time.sleep(.05)
        assert not pending.exists() and xdo("getwindowfocus") == main, "Vim did not regain focus"

    def quick(query, *moves):
        editor()
        key("ctrl+shift+p")
        window("^Quick open$")
        text(query)
        if query[0] in "&%~=[,'@#":
            time.sleep(.55)
        key(*moves, "Return")
        time.sleep(.65)  # Let GTK unmap the modal before refocusing the parent.

    def privacy(enabled):
        editor()
        key("F4")
        deadline = time.monotonic() + 4
        while time.monotonic() < deadline:
            if xdo("getwindowname", main).startswith("Private ") == enabled:
                return
            time.sleep(.05)
        raise AssertionError(f"Failed to set tab privacy to {enabled}")

    main = window("Temper")
    xdo("windowsize", "--sync", main, 1390, 835)
    expect("start.txt", 1, 1)
    quick(SPECIAL + ":2:4")
    focus(main)
    expect(SPECIAL, 2, 4)  # The second Chinese character starts at byte 4.
    quick(":3:6")
    focus(main)
    expect(SPECIAL, 3, 6)
    print("PASS Quick open escaped filename, UTF-8 byte column and current buffer jump", flush=True)

    # Four matching files fit on one page. Page Down reaches the last one.
    quick("pick:1:2", "Page_Down", "Up")
    focus(main)
    expect("pick-2.txt", 1, 2)
    print("PASS Page Down, Up and Enter opened the third matching file", flush=True)

    editor()
    key("ctrl+shift+f")
    dialog = window("^Search project$")
    text("(needle|test)(34|42)")
    key("Tab", "space")  # Search options, initially focused on Smart case.
    key("space", "Down", "Return")  # Match case.
    time.sleep(.4)
    click(dialog, 380, 193)  # Regular expression.
    click(dialog, 380, 228)  # Match whole words.
    click(dialog, 380, 294)  # File pattern.
    text("src/*.rs")
    key("Escape")
    focus(dialog)
    click(dialog, 485, 55)  # Search.
    matches = home / "matches"
    deadline = time.monotonic() + 8
    while not matches.exists() and proc.poll() is None and time.monotonic() < deadline:
        time.sleep(.05)
    target = work / "src/candidate.rs"
    assert matches.exists(), "Vim did not receive a quickfix list"
    actual = matches.read_text().splitlines()
    assert actual == [f"{target}:4:5", f"{target}:5:3"], f"Unexpected quickfix list: {actual}"
    time.sleep(.35)
    click(dialog, 148, 156)  # Select the second result and its quickfix index.
    time.sleep(.65)
    focus(main)
    expect("src/candidate.rs", 5, 3)
    key("shift+F8")
    expect("src/candidate.rs", 4, 5)
    key("F8")
    expect("src/candidate.rs", 5, 3)
    print("PASS case, regex, whole words, glob, Vim quickfix positions and Shift+F8/F8", flush=True)

    # Select the second command. Merely displaying the suggested make command must not run it.
    quick(">project", "Down", "Page_Up", "Down")
    window("^Build project$")
    marker = work / "build-marker"
    time.sleep(.5)
    assert not marker.exists(), "Build ran without an explicit request"
    key("F5")
    deadline = time.monotonic() + 8
    while not marker.exists() and proc.poll() is None and time.monotonic() < deadline:
        time.sleep(.05)
    assert marker.exists() and marker.read_text() == "ran\n", "F5 should run the visible command once"
    key("Escape")
    focus(main)
    expect("src/candidate.rs", 5, 3)
    print("PASS command selection, explicit F5 build and preserved Vim location", flush=True)

    for query, title in ((">simplegit", "Git changes"), (">search", "Search project")):
        quick(query)
        window("^" + title + "$")
        key("Escape")
        focus(main)
        expect("src/candidate.rs", 5, 3)
        print(f"PASS {query} opened {title} and preserved the Vim location", flush=True)

    quick("$fix")
    history = window("^Git history$")
    check_history_text(history, key, click)
    key("Escape")
    hidden("^Git history$")
    editor()
    expect("src/candidate.rs", 5, 3)
    key("h")  # Confirm the real editor receives input again.
    expect("src/candidate.rs", 5, 2)
    print("PASS $fix opened Git history and Escape returned to the unmodified Vim buffer", flush=True)

    privacy(True)
    for query in ("$fix", ">Git history"):
        quick(query)
        hidden("^Quick open$")
        hidden("^Git history$")
        assert xdo("getwindowname", main).startswith("Private ")
    for query in ("'start", "]HEAD", "+needle", "[git"):
        quick(query)
        window("^Quick open$")
        hidden("^Compare Git ref$")
        hidden("^Search changed files$")
        key("Escape")
        hidden("^Quick open$")
    privacy(False)
    quick(">Git history")
    window("^Git history$")
    key("Escape")
    editor()
    key("l")
    expect("src/candidate.rs", 5, 3)
    print("PASS private tabs blocked Git shortcuts and recent files, then public access resumed", flush=True)
    # Exercise both real tags addresses, a search, and the original Vim
    # list selection after hiding every result except the one we need.
    (work / "helpers.cpp").write_text("int size();\nint square(int x) { return x * x; }\n")
    (work / "tags").write_text('test34\tsrc/candidate.rs\t5;"\tf\n'
                               'square\thelpers.cpp\t/^int square(int x) { return x * x; }$/;"\tf\n')
    quick(":2")
    expect("src/candidate.rs", 2, 1)
    quick("@test34")
    expect("src/candidate.rs", 5, 3)
    quick("#square")
    expect("helpers.cpp", 2, 5)
    quick("'candidate")
    expect("src/candidate.rs", 5, 1)  # Vim's default :buffer resets the column.
    quick("[needle42")
    expect("src/candidate.rs", 4, 5)
    print("PASS document and project tags, recent file and current-file diagnostics", flush=True)

    (work / "src/todo.txt").write_text("urgent.run\n// FIXME: urgent.run task\n// TODO: urgentXrun\n")
    for query, entries in (("!urgent.run", ["1:1", "2:11"]), ("^urgent.run", ["2:4"])):
        matches.unlink(missing_ok=True)
        quick(query)
        window("^Search project$")
        deadline = time.monotonic() + 8
        while not matches.exists() and proc.poll() is None and time.monotonic() < deadline:
            time.sleep(.05)
        assert matches.exists(), query
        actual = matches.read_text().splitlines()
        assert actual == [f"{work}/src/todo.txt:{loc}" for loc in entries], (query, actual)
        key("Escape")
    quick("&fixme")
    expect("src/todo.txt", 2, 4)
    print("PASS literal text and filtered TODO shortcuts, opening the published quickfix result", flush=True)
    editor()
    text(":qa!")
    key("Return")
    assert proc.wait(timeout=8) == 0


def run(binary, home):
    work = home / "project"
    (work / "src").mkdir(parents=True)
    (home / "runtime").mkdir(mode=0o700)
    (home / "config/temper").mkdir(parents=True)
    (home / "config/gtk-4.0").mkdir()
    (home / "config/gtk-4.0/settings.ini").write_text("[Settings]\ngtk-enable-animations=false\n")
    (home / "config/temper/config.toml").write_text(CONFIG)
    (home / ".vimrc").write_text(VIMRC)
    (work / "Makefile").write_text("all:\n\t@echo ran >> build-marker\n")
    # Earlier files and lines would win without the folder, extension, case or word filters.
    (work / "start.txt").write_text("first line\n")
    for i in range(4):
        (work / f"pick-{i}.txt").write_text("column two\n")
    (work / SPECIAL).write_text("First line\n示例文字\nThird text\nneedle42\n")
    (work / "src/a.txt").write_text("needle42\n")
    (work / "src/candidate.rs").write_text("Needle34\nneedle42x\nother words\n猫 needle42\n  test34\n")
    env = {k: os.environ[k] for k in ("DISPLAY", "XAUTHORITY", "PATH", "LD_LIBRARY_PATH",
                                     "VIMRUNTIME", "XDG_DATA_DIRS") if k in os.environ}
    env.update(HOME=str(home), PWD=str(work), SHELL="/bin/bash", LC_ALL="C.UTF-8",
               GTK_A11Y="none", G_DEBUG="fatal-criticals", GDK_BACKEND="x11", GSK_RENDERER="cairo",
               GSETTINGS_BACKEND="memory", XDG_RUNTIME_DIR=str(home / "runtime"),
               XDG_CONFIG_HOME=str(home / "config"), XDG_CACHE_HOME=str(home / "cache"),
               XDG_DATA_HOME=str(home / "data"), XDG_STATE_HOME=str(home / "state"),
               GIT_CONFIG_NOSYSTEM="1", GIT_CONFIG_GLOBAL="/dev/null", GIT_TERMINAL_PROMPT="0")

    def git(*args):
        sp.run(["git", "-c", "user.name=Tester", "-c", "user.email=test@example.invalid", *args],
               env=env, cwd=work, check=True, timeout=10)

    git("init", "-q", "-b", "main")
    git("add", "--", "start.txt")
    git("commit", "-qm", "Fix the first line")
    git("add", "--", "src/candidate.rs")
    git("commit", "-qm", "Add search examples")
    proc = sp.Popen([binary, "--no-restore", "--ide", work / "start.txt"], cwd=work, env=env)
    try:
        check(proc, home, work)
    finally:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=4)
            except sp.TimeoutExpired:
                proc.kill()
                proc.wait()


if __name__ == "__main__":
    if len(sys.argv) != 2 or not os.environ.get("DISPLAY"):
        raise SystemExit("Usage: xvfb-run -a -s '-screen 0 1420x850x24' "
                         "python3 tests/live/project_search.py build/temper")
    if not all(shutil.which(tool) for tool in ("vim", "git", "make", "xdotool")):
        raise SystemExit("Vim 9.1, Git, make and xdotool are required")
    with tempfile.TemporaryDirectory(prefix="temper-search-test-") as tmp:
        run(Path(sys.argv[1]).resolve(strict=True), Path(tmp).resolve())
