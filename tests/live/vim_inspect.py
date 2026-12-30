#!/usr/bin/env python3
"""Check Quick open's current-file inspector against a real Vim 9.1 session.

    xvfb-run -a -s '-screen 0 1420x850x24' python3 tests/live/vim_inspect.py build/temper

python3-tk also checks the preview's text. Optional --screenshots DIR requires ImageMagick.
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
"""
VIMRC = r"""
set nocompatible noswapfile viminfo= nomodeline hidden nostartofline ttimeout ttimeoutlen=50
func! Tick(timer)
    if mode(1) !=# 'n' || !filereadable($HOME . '/request')
        return
    endif
    let action = readfile($HOME . '/request')[0]
    call delete($HOME . '/request')
    if action ==# 'dirty'
        call setline(84, '# 中文 unsaved diagnostics')
    elseif action ==# 'replace'
        let updated = deepcopy(g:items)
        let updated[1].lnum = 52
        call setqflist([], 'r', {'items': updated, 'idx': 1})
    endif
    let fields = {'id': 0, 'idx': 0, 'changedtick': 0}
    let state = {'position': [expand('%:p'), line('.'), col('.')], 'view': winsaveview(),
                \ 'window': win_getid(), 'buffer': bufnr(), 'dirty': &modified, 'tick': b:changedtick,
                \ 'jumps': getjumplist(), 'qf': getqflist(fields), 'loc': getloclist(0, fields)}
    call writefile([json_encode(state)], $HOME . '/writing')
    call rename($HOME . '/writing', $HOME . '/state')
endfunc
func! Fixture()
    let g:items = [
                \ {'filename': 'tests/test_contest.py', 'type': 'E', 'lnum': 1, 'col': 1, 'text': 'outside'},
                \ {'bufnr': bufnr(), 'type': 'E', 'lnum': 4, 'col': 3, 'text': 'missing name'},
                \ {'bufnr': bufnr(), 'type': 'E', 'lnum': 84, 'col': 6, 'text': 'wrong type'}]
    call setqflist([], ' ', {'items': g:items, 'idx': 1})
    call setloclist(0, [], ' ', {'items': [
                \ {'filename': 'tests/test_contest.py', 'type': 'W', 'lnum': 1, 'col': 1, 'text': 'outside'},
                \ {'bufnr': bufnr(), 'type': 'W', 'lnum': 32, 'col': 3, 'text': 'unused value'}], 'idx': 1})
    call timer_start(50, 'Tick', {'repeat': -1})
endfunc
au VimEnter * call Fixture()
"""


def exercise(proc, home, project, shots):
    def wait(check, reason):
        deadline = time.monotonic() + 8
        while proc.poll() is None and time.monotonic() < deadline:
            if result := check():
                return result
            time.sleep(.05)
        raise AssertionError(f"{reason} (exit={proc.poll()})")

    def sample(action="inspect"):
        # Vim's timer answers even while a modal owns keyboard focus.
        state = home / "state"
        state.unlink(missing_ok=True)
        (home / "next").write_text(action + "\n")
        (home / "next").rename(home / "request")
        wait(state.exists, "Vim did not answer in Normal mode")
        return json.loads(state.read_text())

    def xdo(*args):
        return sp.check_output(["xdotool", *map(str, args)], text=True, timeout=10).strip()

    def key(*keys):
        for chord in keys:
            xdo("key", "--clearmodifiers", "--delay", 35, chord)
            time.sleep(.16)

    def find(title):
        pattern = title if title == "Temper" else "^" + title + "$"
        found = sp.run(["xdotool", "search", "--onlyvisible", "--all", "--pid", str(proc.pid),
                        "--name", pattern], text=True, stdout=sp.PIPE, timeout=5)
        return found.stdout.splitlines()[0] if found.returncode == 0 else None

    def focus(win):
        xdo("windowfocus", "--sync", win)
        time.sleep(.14)
        assert xdo("getwindowfocus") == win

    def shot(name):
        if shots:
            time.sleep(.2)
            sp.run(["import", "-window", "root", shots / (name + ".png")], check=True, timeout=10)

    def picker(query, down=False):
        focus(main)
        sample()
        time.sleep(.2)
        key("ctrl+shift+p")
        win = wait(lambda: find("Quick open"), f"No Quick open for {query}")
        focus(win)
        xdo("type", "--clearmodifiers", "--delay", 28, "--", query)
        time.sleep(.65)  # Wait for the async Vim list and local tags.
        if down:
            key("Down")
        return win

    def jump(line, column, path="contest.py"):
        key("Return")
        wait(lambda: not find("Quick open"), "Enter did not close Quick open")
        focus(main)
        expected = [str(project / path), line, column]
        wait(lambda: sample()["position"] == expected, f"Expected {expected}")
        return sample()

    def preview(popup, name, line, expected):
        before = sample()
        key("ctrl+Return")
        win = wait(lambda: find("Source preview"), "No source preview")
        focus(win)
        shot(name)
        assert sample() == before, "Preview changed the source, view, list or jump history"
        if reader:
            size = dict(row.split("=", 1) for row in xdo("getwindowgeometry", "--shell", win).splitlines())
            xdo("mousemove", "--window", win, int(size["WIDTH"]) // 2, int(size["HEIGHT"]) // 2, "click", 1)

            def copy():
                reader.clipboard_clear()
                reader.clipboard_append("not copied")
                reader.update()
                key("ctrl+a", "ctrl+c")
                reader.update()
                return reader.clipboard_get(type="UTF8_STRING")

            body = copy()
            rows = body.splitlines()
            assert [int(row.split()[0]) for row in rows] == list(range(line - 4, line + 5)), body
            assert expected in rows[4] and "disk version" not in body, body
            key("z")  # Would overwrite an editable selection.
            assert copy() == body, "Source preview is editable"
        key("Escape")
        wait(lambda: not find("Source preview"), "Preview did not close")
        assert find("Quick open") == popup and sample() == before
        focus(popup)

    main = wait(lambda: find("Temper"), "No IDE window")
    xdo("windowsize", "--sync", main, 1390, 835)
    try:
        import tkinter as tk
        reader = tk.Tk()
        reader.withdraw()
    except ImportError:
        reader = None
        print("SKIP preview text checks (requires python3-tk)", flush=True)

    try:
        popup = picker("@checkout")
        preview(popup, "01-symbol-preview", 12, "def checkout():")
        jump(12, 5)
        for query, line in (("[symbol calculate", 20), ("[test login", 42), ("[test logout", 62)):
            picker(query)
            jump(line, 5)
        print("PASS @ preview and jump, [symbol, [test login and camel-case [test logout", flush=True)

        picker("[warning")
        assert jump(32, 3)["loc"]["idx"] == 2
        assert sample("dirty")["dirty"]
        popup = picker("[error", down=True)
        preview(popup, "02-unsaved-preview", 84, "# 中文 unsaved diagnostics")
        after = jump(84, 6)
        assert after["dirty"] and after["qf"]["idx"] == 3 and after["loc"]["idx"] == 2, after
        print("PASS current-file location warning, second quickfix error and unsaved UTF-8 preview", flush=True)

        popup = picker("[error")
        replaced = sample("replace")
        assert replaced["qf"]["id"] == after["qf"]["id"]
        assert replaced["qf"]["changedtick"] != after["qf"]["changedtick"]
        key("ctrl+Return")
        time.sleep(.75)
        shot("03-stale")
        assert not find("Source preview") and find("Quick open") == popup and sample() == replaced
        key("Escape")
        wait(lambda: not find("Quick open"), "Stale picker did not close")
        focus(main)
        assert sample() == replaced and "disk version" in (project / "contest.py").read_text()
        print("PASS stale preview refused without a jump or disk write", flush=True)

        key("u")  # Undo the synthetic unsaved line before resolving related files.
        wait(lambda: not sample()["dirty"], "Failed to undo fixture edit")
        picker("*test")
        shot("04-related")
        jump(1, 1, "tests/test_contest.py")
        print("PASS *test chose tests/test_contest.py", flush=True)
        xdo("type", "--clearmodifiers", "--delay", 30, "--", ":qa!")
        key("Return")
        assert proc.wait(timeout=8) == 0
    finally:
        if reader:
            reader.destroy()


def run(binary, home, shots):
    project = home / "project"
    (project / "tests").mkdir(parents=True)
    (home / "runtime").mkdir(mode=0o700)
    (home / "config/temper").mkdir(parents=True)
    (home / "config/temper/config.toml").write_text(CONFIG)
    (home / "config/gtk-4.0").mkdir()
    (home / "config/gtk-4.0/settings.ini").write_text("[Settings]\ngtk-enable-animations=false\n")
    (home / ".vimrc").write_text(VIMRC)
    lines = [f"# source line {n}" for n in range(1, 95)]
    tags = {"checkout": 12, "calculate": 20, "test_login": 42, "testLogout": 62}
    for symbol, line in tags.items():
        lines[line - 1] = f"def {symbol}(): pass"
    lines[83] = "# disk version"
    (project / "contest.py").write_text("\n".join(lines) + "\n")
    (project / "tags").write_text("".join(f'{key}\tcontest.py\t{line};"\tf\n' for key, line in tags.items()))
    (project / "tests/test_contest.py").write_text("def test_contest(): pass\n")
    (project / "contest.hpp").write_text("// test in the filename only\n")
    (project / "tests/test_bar.py").write_text("def test_bar(): pass\n")
    env = {k: os.environ[k] for k in ("DISPLAY", "XAUTHORITY", "PATH", "LD_LIBRARY_PATH",
                                     "VIMRUNTIME", "XDG_DATA_DIRS") if k in os.environ}
    env.update(HOME=str(home), PWD=str(project), SHELL="/bin/bash", LC_ALL="C.UTF-8",
               GTK_A11Y="none", G_DEBUG="fatal-criticals", GDK_BACKEND="x11", GSK_RENDERER="cairo",
               GSETTINGS_BACKEND="memory", XDG_RUNTIME_DIR=str(home / "runtime"),
               XDG_CONFIG_HOME=str(home / "config"), XDG_CACHE_HOME=str(home / "cache"),
               XDG_DATA_HOME=str(home / "data"), XDG_STATE_HOME=str(home / "state"))
    proc = sp.Popen([binary, "--no-restore", "--ide", project / "contest.py"], cwd=project, env=env)
    try:
        exercise(proc, home, project, shots)
    except Exception:
        if shots:
            sp.run(["import", "-window", "root", shots / "failure.png"], timeout=10)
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
    if not all(shutil.which(tool) for tool in ("vim", "xdotool")):
        parser.error("Vim 9.1 and xdotool are required")
    if args.screenshots:
        if not shutil.which("import"):
            parser.error("ImageMagick is required for --screenshots")
        args.screenshots.mkdir(mode=0o700, parents=True)
    with tempfile.TemporaryDirectory(prefix="temper-vim-inspect-") as tmp:
        run(args.binary.resolve(strict=True), Path(tmp).resolve(), args.screenshots)
