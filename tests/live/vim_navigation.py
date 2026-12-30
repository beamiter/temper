#!/usr/bin/env python3
"""Real Vim 9 navigation and IDE shortcut check using xdotool.

Run on a private display with Vim 9.1 (channels, timers and Vim9script):

    xvfb-run -a python3 tests/live/vim_navigation.py build/temper
"""
import os
from pathlib import Path
import shutil
import subprocess as sp
import sys
import tempfile
import time


VIMRC = r"""
set nocompatible noswapfile viminfo= noshowmode hidden nostartofline ttimeout ttimeoutlen=50
func! Trace(timer)
    let pos = mode(1) ==# 'n' ? expand('%:t') . ':' . line('.') . ':' . col('.') : mode(1)
    if pos !=# get(g:, 'last_position', '')
        call writefile([pos], $HOME . '/position')
        let g:last_position = pos
    endif
endfunc
au VimEnter * call timer_start(50, 'Trace', {'repeat': -1})
au VimEnter * call setqflist([{'filename': 'a.txt', 'lnum': 3, 'col': 2, 'text': 'one'},
            \ {'filename': 'a.txt', 'lnum': 4, 'col': 3, 'text': 'two'}])
au VimEnter * badd b.txt
nnoremap <C-G> :call writefile(['g'], $HOME . '/keys', 'a')<CR>
nnoremap <C-P> :call writefile(['p'], $HOME . '/keys', 'a')<CR>
nnoremap <C-O> :call writefile(['o'], $HOME . '/keys', 'a')<CR>
nnoremap <C-W> :call writefile(['w'], $HOME . '/keys', 'a')<CR>
nnoremap <F8> :call writefile([empty(popup_list()) ? 'f8' : 'popup'], $HOME . '/keys', 'a')<CR>
nnoremap <F9> :call popup_create('Test popup', {})<CR>
"""
CONFIG = """
show_welcome_on_startup = false
workspace_wallpaper = false
wallpaper_animation = false
command_history_enabled = false
eva_companion_enabled = false
ai_enabled = false
sidebar_visible = false
"""
CUSTOM = """
[keybindings]
vim_goto_line = "F6"
vim_next_diagnostic = false
toggle_search = "Alt+Left"
"""


def check(proc, home, custom):
    def xdo(*args):
        return sp.check_output(["xdotool", *map(str, args)], text=True, timeout=12).strip()

    def focus(window):
        xdo("windowfocus", "--sync", window)
        time.sleep(0.15)

    def window(title):
        win = xdo("search", "--sync", "--onlyvisible", "--all", "--pid", proc.pid,
                  "--name", title).splitlines()[0]
        focus(win)
        return win

    def key(chord):
        xdo("key", "--clearmodifiers", chord)
        time.sleep(0.2)

    def expect(name, expected):
        path = home / name
        end = time.monotonic() + 8
        actual = None
        while proc.poll() is None and time.monotonic() < end:
            if path.exists():
                actual = path.read_text().strip()
                if actual == expected:
                    return
            time.sleep(0.05)
        raise AssertionError(f"{name}: expected {expected!r}, found {actual!r}, exit={proc.poll()}")

    main = window("Temper")
    expect("position", "a.txt:1:1")
    time.sleep(0.5)
    key("F6" if custom else "ctrl+shift+g")
    window("^Go to line$")
    key("ctrl+a")
    xdo("type", "--delay", "12", "--", "1:0")
    key("Return")
    assert xdo("getwindowfocus", "getwindowname") == "Go to line"
    key("ctrl+a")
    xdo("type", "--delay", "12", "--", "2:4")
    key("Return")
    focus(main)
    expect("position", "a.txt:2:4")  # The second Chinese character starts at byte 4.
    if custom:
        key("F8")
        expect("keys", "f8")
        key("alt+Left")
        expect("position", "a.txt:2:4")
        print("PASS rebound Go to line, disabled F8, global override of Alt+Left")
        return

    for chord, position in (("alt+Left", "a.txt:1:1"), ("alt+Right", "a.txt:2:4"),
                            ("F8", "a.txt:4:3"), ("shift+F8", "a.txt:3:2"),
                            ("ctrl+shift+Page_Down", "b.txt:1:1"),
                            ("ctrl+shift+Page_Up", "a.txt:3:2")):
        key(chord)
        expect("position", position)
    print("PASS UTF-8 byte column, Vim jump list, quickfix and buffer navigation")

    for char in "gpow":
        key("ctrl+" + char)
    expect("keys", "g\np\no\nw")
    for char, title in (("p", "Quick open"), ("f", "Search project"), ("b", "Build project")):
        key("ctrl+shift+" + char)
        window("^" + title + "$")
        key("Escape")
        focus(main)
    key("ctrl+shift+o")
    window("^Open in Vim$")
    key("ctrl+l")
    # Clear the chooser's initial slash and any completion after the cursor.
    key("Home")
    xdo("key", "--clearmodifiers", "shift+End", "Delete")
    xdo("type", "--delay", "2", "--", home / "work/b.txt")
    xdo("key", "--clearmodifiers", "shift+End", "Delete")
    key("Return")
    expect("position", "b.txt:1:1")
    focus(main)
    key("ctrl+shift+Page_Up")
    expect("position", "a.txt:3:2")
    print("PASS ordinary Ctrl+G/P/O/W mapped by Vim, IDE quick open, search, build and file chooser")

    def append(char, position):
        key("shift+a")
        expect("position", "i")
        xdo("type", "--", char)
        key("Escape")
        expect("position", position)
        time.sleep(0.15)  # Let the Normal-mode heartbeat reach GTK before the next shortcut.

    append("x", "a.txt:3:6")
    key("ctrl+shift+w")
    expect("position", "a.txt:3:6")
    expect("work/a.txt", "first\n第二行\nthird\nfourth")
    key("ctrl+s")
    expect("work/a.txt", "first\n第二行\nthirdx\nfourth")
    append("y", "a.txt:3:7")
    key("ctrl+shift+Page_Down")
    expect("position", "b.txt:1:1")
    append("z", "b.txt:1:6")
    key("ctrl+shift+s")
    expect("work/a.txt", "first\n第二行\nthirdxy\nfourth")
    expect("work/b.txt", "helloz")
    key("ctrl+shift+w")
    expect("position", "a.txt:3:7")
    print("PASS protected close, save, save all and close buffer")
    key("F9")
    key("F8")
    expect("keys", "g\np\no\nw\npopup")
    print("PASS Vim receives F8 while a popup is active")


def run(binary, home, custom):
    work = home / "work"
    work.mkdir()
    (home / "runtime").mkdir(mode=0o700)
    (home / "config/temper").mkdir(parents=True)
    (home / "config/temper/config.toml").write_text(CONFIG + (CUSTOM if custom else ""))
    (work / "a.txt").write_text("first\n第二行\nthird\nfourth\n")
    (work / "b.txt").write_text("hello\n")
    (home / ".vimrc").write_text(VIMRC)
    env = {k: os.environ[k] for k in ("DISPLAY", "XAUTHORITY", "PATH", "LD_LIBRARY_PATH",
                                    "VIMRUNTIME", "XDG_DATA_DIRS") if k in os.environ}
    env.update(HOME=str(home), PWD=str(work), SHELL="/bin/bash", LC_ALL="C.UTF-8",
               GTK_A11Y="none", G_DEBUG="fatal-criticals", GDK_BACKEND="x11", GSK_RENDERER="cairo",
               GSETTINGS_BACKEND="memory", XDG_RUNTIME_DIR=str(home / "runtime"),
               XDG_CONFIG_HOME=str(home / "config"), XDG_CACHE_HOME=str(home / "cache"),
               XDG_DATA_HOME=str(home / "data"), XDG_STATE_HOME=str(home / "state"))
    proc = sp.Popen([binary, "--ide", work / "a.txt"], cwd=work, env=env)
    try:
        check(proc, home, custom)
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
        raise SystemExit("Usage: xvfb-run -a python3 tests/live/vim_navigation.py build/temper")
    if not shutil.which("vim") or not shutil.which("xdotool"):
        raise SystemExit("Vim 9.1 and xdotool are required")
    for override in (False, True):
        with tempfile.TemporaryDirectory(prefix="temper-vim-test-") as tmp:
            run(Path(sys.argv[1]).resolve(strict=True), Path(tmp).resolve(), override)
