#!/usr/bin/env python3
"""Check Quick open against a real Vim 9.1 quickfix list, buffers and windows.

    xvfb-run -a -s '-screen 0 1420x850x24' python3 tests/live/vim_picker.py build/temper
"""
import json
import os
from pathlib import Path
import shutil
import subprocess as sp
import sys
import tempfile
import time


VIMRC = r"""
set nocompatible noswapfile viminfo= nomodeline hidden nostartofline ttimeout ttimeoutlen=50
func! Report()
    let info = getqflist({'id': 0, 'idx': 0, 'title': 0, 'items': 0, 'changedtick': 0})
    let state = {'file': expand('%:p'), 'line': line('.'), 'col': col('.'), 'buf': bufnr(),
                \ 'win': win_getid(), 'wins': winnr('$'), 'start': g:origin, 'other': g:other,
                \ 'parked': g:parked, 'quickfix': info, 'command': histget(':', -1),
                \ 'draft': getbufline(g:draft, 1, '$'), 'modified': getbufvar(g:draft, '&modified')}
    call writefile([json_encode(state)], $HOME . '/writing')
    call rename($HOME . '/writing', $HOME . '/state.json')
endfunc
nnoremap <silent> <F6> <Cmd>call Report()<CR>

func! Tick(timer)
    if mode(1) !=# 'n'
        return
    endif
    if filereadable($HOME . '/replace')
        " Keep the same list id and length. Only its changedtick and contents change.
        let replacement = deepcopy(g:hits)
        let replacement[4] = {'filename': 'changed.txt', 'lnum': 2, 'col': 3, 'text': 'needle changed'}
        call setqflist([], 'r', {'title': 'Updated diagnostics', 'items': replacement, 'idx': 1})
        call delete($HOME . '/replace')
    endif
    if filereadable($HOME . '/normal')
        call delete($HOME . '/normal')
    endif
endfunc

func! Fixture()
    let g:draft = bufnr()
    let g:origin = win_getid()
    call setline(1, 'unsaved start')
    rightbelow vsplit right-pane.txt
    let g:other = win_getid()
    call cursor(3, 4)
    call win_gotoid(g:origin)
    badd parked-buffer.txt
    let g:parked = bufnr('parked-buffer.txt')
    call bufload(g:parked)
    let g:hits = [
                \ {'filename': 'start.txt', 'lnum': 1, 'col': 1, 'text': 'unrelated'},
                \ {'filename': $HOME . '/outside.txt', 'lnum': 1, 'col': 1, 'text': 'needle outside'},
                \ {'valid': 0, 'text': 'needle invalid'},
                \ {'filename': 'diagnostics.txt', 'lnum': 2, 'col': 4, 'text': 'needle first'},
                \ {'filename': 'diagnostics.txt', 'lnum': 4, 'col': 8, 'text': 'needle second'}]
    call setqflist([], ' ', {'title': 'Fixture diagnostics', 'items': g:hits, 'idx': 1})
    call timer_start(50, 'Tick', {'repeat': -1})
    call writefile(['ready'], $HOME . '/ready')
endfunc
au VimEnter * call Fixture()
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
"""


def exercise(proc, home, project):
    def wait(test, reason):
        deadline = time.monotonic() + 8
        while proc.poll() is None and time.monotonic() < deadline:
            if value := test():
                return value
            time.sleep(.05)
        raise AssertionError(f"{reason} (exit={proc.poll()})")

    def xdo(*args):
        return sp.check_output(["xdotool", *map(str, args)], text=True, timeout=10).strip()

    def key(chord):
        xdo("key", "--clearmodifiers", "--delay", 35, chord)
        time.sleep(.15)

    def visible(pattern):
        found = sp.run(["xdotool", "search", "--onlyvisible", "--all", "--pid", str(proc.pid),
                        "--name", pattern], text=True, stdout=sp.PIPE, timeout=5)
        return found.stdout.splitlines()[0] if found.returncode == 0 else None

    def focus(win):
        xdo("windowfocus", "--sync", win)
        time.sleep(.15)

    def signal(name):
        marker = home / name
        marker.touch()
        wait(lambda: not marker.exists(), f"Vim did not acknowledge {name!r}")

    def editor():
        focus(main)
        signal("normal")
        time.sleep(.18)  # Wait for a fresh Normal-mode snapshot after the modal closes.
        assert xdo("getwindowfocus") == main

    def report():
        editor()
        output = home / "state.json"
        output.unlink(missing_ok=True)
        key("F6")
        wait(output.exists, "Vim did not receive the F6 mapping")
        state = json.loads(output.read_text())
        assert state["draft"] == ["unsaved start"] and state["modified"], state
        assert state["wins"] == 2, state
        return state

    def expect(file, line, col, index, win="start", replaced=False):
        state = report()
        actual = (state["file"], state["line"], state["col"], state["quickfix"]["idx"], state["win"])
        expected = (str(project / file), line, col, index, initial[win])
        assert actual == expected, f"Expected {expected}, found {actual}, last command {state['command']!r}"
        before = initial["quickfix"]
        after = state["quickfix"]
        assert after["id"] == before["id"], "The picker replaced the Vim quickfix list"
        if replaced:
            assert after["changedtick"] != before["changedtick"], after
            assert after["title"] == "Updated diagnostics" and after["items"][4]["text"] == "needle changed", after
        else:
            assert all(after[k] == before[k] for k in ("title", "items", "changedtick")), after
        return state

    def quick(query, down=False, replace=False):
        editor()
        key("ctrl+shift+p")
        popup = wait(lambda: visible("^Quick open$"), f"Quick open did not appear for {query!r}")
        focus(popup)
        xdo("type", "--clearmodifiers", "--delay", "20", "--", query)
        time.sleep(.65)  # The picker fetches an asynchronous snapshot from this Vim instance.
        if down:
            key("Down")
        if replace:
            signal("replace")
        key("Return")
        time.sleep(.4)
        if replace and visible("^Quick open$"):
            # A rejected item may leave the picker open with a stale-data notice.
            key("Escape")
        wait(lambda: not visible("^Quick open$"), f"Quick open stayed open for {query!r}")

    main = wait(lambda: visible("Temper"), "Temper did not appear")
    xdo("windowsize", "--sync", main, 1390, 835)
    wait((home / "ready").exists, "Vim did not finish loading the fixture")
    initial = report()
    assert initial["win"] == initial["start"] and initial["file"] == str(project / "start.txt"), initial
    assert initial["quickfix"]["idx"] == 1 and len(initial["quickfix"]["items"]) == 5, initial

    # Items 2 and 3 match the text but are outside this project or invalid.
    quick("&needle", down=True)
    expect("diagnostics.txt", 4, 8, 5)
    key("shift+F8")
    expect("diagnostics.txt", 2, 4, 4)  # Second Chinese character, UTF-8 byte column four.
    key("F8")
    expect("diagnostics.txt", 4, 8, 5)
    print("PASS &needle selected quickfix item 5 and Shift+F8/F8 preserved Vim navigation", flush=True)

    quick("%parked")
    picked = expect("parked-buffer.txt", 1, 1, 5)
    assert picked["buf"] == initial["parked"], picked
    quick("~right-pane")
    expect("right-pane.txt", 3, 4, 5, "other")
    print("PASS % selected the loaded buffer and ~ focused the existing split at its cursor", flush=True)

    quick("./&needle")
    expect("&needle", 1, 1, 5, "other")
    print("PASS ./&needle opened a literal filename and retained the quickfix list", flush=True)

    quick("&needle", down=True, replace=True)
    expect("&needle", 1, 1, 1, "other", replaced=True)
    quick("&changed")
    expect("changed.txt", 2, 3, 5, "other", replaced=True)
    assert (project / "start.txt").read_text() == "original on disk\n"
    print("PASS stale choice rejected, reopened picker saw the replacement and preserved the draft", flush=True)


def run(binary, home):
    project = home / "project"
    project.mkdir()
    (home / "runtime").mkdir(mode=0o700)
    (home / "config/temper").mkdir(parents=True)
    (home / "config/temper/config.toml").write_text(CONFIG)
    (home / "config/gtk-4.0").mkdir()
    (home / "config/gtk-4.0/settings.ini").write_text("[Settings]\ngtk-enable-animations=false\n")
    (home / ".vimrc").write_text(VIMRC)
    (home / "outside.txt").write_text("outside project\n")
    (project / "start.txt").write_text("original on disk\n")
    (project / "right-pane.txt").write_text("right\nsecond\nthird line\n")
    (project / "parked-buffer.txt").write_text("hidden buffer\n")
    (project / "diagnostics.txt").write_text("first\n中文列\nthird\nfourth token\n")
    (project / "changed.txt").write_text("first\nchanged\n")
    (project / "&needle").write_text("literal filename\n")
    env = {k: os.environ[k] for k in ("DISPLAY", "XAUTHORITY", "PATH", "LD_LIBRARY_PATH",
                                     "VIMRUNTIME", "XDG_DATA_DIRS") if k in os.environ}
    env.update(HOME=str(home), PWD=str(project), SHELL="/bin/bash", LC_ALL="C.UTF-8",
               GTK_A11Y="none", G_DEBUG="fatal-criticals", GDK_BACKEND="x11", GSK_RENDERER="cairo",
               GSETTINGS_BACKEND="memory", XDG_RUNTIME_DIR=str(home / "runtime"),
               XDG_CONFIG_HOME=str(home / "config"), XDG_CACHE_HOME=str(home / "cache"),
               XDG_DATA_HOME=str(home / "data"), XDG_STATE_HOME=str(home / "state"))
    proc = sp.Popen([binary, "--no-restore", "--ide", project / "start.txt"], cwd=project, env=env)
    try:
        exercise(proc, home, project)
    finally:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=4)
            except sp.TimeoutExpired:
                proc.kill()
                proc.wait()


if __name__ == "__main__":
    if len(sys.argv) != 2 or "xvfb-run." not in os.environ.get("XAUTHORITY", ""):
        raise SystemExit("Usage: xvfb-run -a -s '-screen 0 1420x850x24' "
                         "python3 tests/live/vim_picker.py build/temper")
    if not all(shutil.which(name) for name in ("vim", "xdotool")):
        raise SystemExit("Vim 9.1 and xdotool are required")
    with tempfile.TemporaryDirectory(prefix="temper-vim-picker-") as tmp:
        run(Path(sys.argv[1]).resolve(strict=True), Path(tmp).resolve())
