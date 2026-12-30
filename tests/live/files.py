#!/usr/bin/env python3
"""Test the real Files sidebar on a private X display.

Requires Xvfb, xauth, python3-tk, Bash and xdotool. Run from the repository root:

    xvfb-run -a python3 tests/live/files.py build/temper
"""
import json
import os
from pathlib import Path
import shutil
import subprocess as sp
import sys
import tempfile
import time
import tkinter as tk


def exercise(proc, reader, home, work, target):
    def wait(test, message):
        end = time.monotonic() + 8
        while proc.poll() is None and time.monotonic() < end:
            if value := test():
                return value
            time.sleep(0.05)
        raise AssertionError(f"Failed waiting for {message}, process={proc.poll()}")

    def xdo(*args):
        return sp.check_output(["xdotool", *map(str, args)], text=True, timeout=12)

    def window(pattern):
        return xdo("search", "--sync", "--onlyvisible", "--all", "--pid", proc.pid,
                   "--name", pattern).splitlines()[0]

    def focus(win):
        xdo("windowfocus", "--sync", win)
        time.sleep(0.2)

    def key(chord):
        xdo("key", "--clearmodifiers", chord)
        time.sleep(0.18)

    def text(value):
        xdo("type", "--clearmodifiers", "--delay", "12", "--", value)
        time.sleep(0.12)

    def copied():
        reader.update()
        try:
            return reader.clipboard_get(type="UTF8_STRING")
        except tk.TclError:
            return None

    def location(expected):
        # Copy the actual entry text. A file path is never sent to Bash for inspection.
        reader.clipboard_clear()
        reader.clipboard_append("clipboard not refreshed")
        reader.update()
        key("ctrl+l")
        key("ctrl+c")
        actual = copied()
        assert actual == str(expected), f"expected {expected}, entry copied {actual!r}"

    def probe(index, expected):
        # The isolated shell binds Ctrl+G to record and clear the editable line.
        # The clipboard payload is never executed.
        key("ctrl+g")
        path = home / "readline"
        lines = wait(lambda: path.exists() and len(rows := path.read_text().splitlines()) >= index and rows,
                     f"Readline capture {index}")
        assert lines[index - 1] == expected, f"Readline capture {index}: {lines[index - 1]!r}"

    win = window("Temper")
    focus(win)
    wait(lambda: (home / "ready").exists(), "isolated Bash")
    time.sleep(0.4)
    key("F6")
    time.sleep(0.35)
    location(work)
    text(str(target))
    key("Return")
    location(target)
    key("alt+Left")
    location(work)
    key("alt+Right")
    location(target)
    text("missing-dir")
    key("Return")
    location(target)
    print("PASS open_files, Ctrl+L, Alt+Left/Right and rejected directory", flush=True)

    # Open a file by relative name. This requires a real committed directory change.
    text("proof.txt")
    key("Return")
    preview = window("^Local source preview$")
    focus(preview)
    key("alt+c")
    assert (value := copied()) == str(target / "proof.txt") + ":1", f"Unexpected preview: {value!r}"
    key("alt+l")
    assert (copied() or "").rstrip() == "file tree probe"
    key("Escape")
    focus(win)
    location(target)
    marker = "sidebar-only-paste-probe"
    text(marker)
    key("ctrl+a")
    key("ctrl+c")
    assert (value := copied()) == marker, f"Unexpected clipboard: {value!r}"
    key("ctrl+shift+l")
    time.sleep(0.4)
    key("Escape")
    probe(1, "")
    # Positive control: same configured chord, same clipboard, terminal focus.
    assert (value := copied()) == marker, f"Unexpected clipboard: {value!r}"
    key("ctrl+shift+l")
    time.sleep(0.4)
    probe(2, marker)
    print("PASS Ctrl+Shift+L did not leak from the sidebar and pasted once with VTE focused", flush=True)
    # Reopen the sidebar and replace the uncommitted marker in the address bar.
    key("F6")
    key("ctrl+l")
    text(str(target))
    key("Return")
    location(target)
    key("ctrl+shift+n")
    prompt = window("^New folder$")
    focus(prompt)
    name = "made from keys"
    text(name)
    assert not (target / name).exists(), "The prompt committed before confirmation"
    key("Return")
    wait(lambda: (target / name).is_dir(), "new folder in displayed directory")
    assert not (work / name).exists()
    focus(win)
    location(target)
    key("ctrl+shift+l")
    time.sleep(0.4)
    key("Escape")
    probe(3, "")
    print("PASS file preview, Ctrl+Shift+N, restored path focus and post-write paste isolation", flush=True)
    key("ctrl+shift+w")
    code = proc.wait(timeout=8)
    assert code == 0, code


def main():
    if len(sys.argv) != 2 or "xvfb-run." not in os.environ.get("XAUTHORITY", ""):
        raise SystemExit("Run xvfb-run -a python3 tests/live/files.py build/temper")
    shell = shutil.which("bash")
    if not shell or not shutil.which("xdotool"):
        raise SystemExit("Bash and xdotool are required")
    shell = str(Path(shell).absolute())
    binary = Path(sys.argv[1]).resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="temper-files-") as temp:
        home = Path(temp).resolve()
        work = home / "work"
        target = work / "sample folder"
        target.mkdir(parents=True)
        (target / "proof.txt").write_text("file tree probe\n")
        (home / "runtime").mkdir(mode=0o700)
        (home / "config/temper").mkdir(parents=True)
        (home / ".bashrc").write_text(r"""
unset HISTFILE
PS1='test $ '
__temper_capture_line() {
    printf '%s\n' "$READLINE_LINE" >> "$HOME/readline"
    READLINE_LINE=
    READLINE_POINT=0
}
bind -x '"\C-g":__temper_capture_line'
echo ready > "$HOME/ready"
""")
        (home / "config/temper/config.toml").write_text(f"""
shell = {json.dumps(shell)}
show_welcome_on_startup = false
workspace_wallpaper = false
wallpaper_animation = false
notify_long_blocks = false
command_history_enabled = false
eva_companion_enabled = false
ai_enabled = false
sidebar_view = "tabs"
sidebar_visible = false
sidebar_width = 320
[keybindings]
open_files = "F6"
paste = "Ctrl+Shift+L"
""")
        env = {k: os.environ[k] for k in ("DISPLAY", "XAUTHORITY", "PATH", "LD_LIBRARY_PATH", "XDG_DATA_DIRS")
               if k in os.environ}
        env.update(HOME=str(home), PWD=str(work), SHELL=shell, LC_ALL="C.UTF-8",
                   GTK_A11Y="none", G_DEBUG="fatal-criticals", GDK_BACKEND="x11", GSK_RENDERER="cairo",
                   GSETTINGS_BACKEND="memory", XDG_RUNTIME_DIR=str(home / "runtime"),
                   XDG_CONFIG_HOME=str(home / "config"), XDG_STATE_HOME=str(home / "state"),
                   XDG_DATA_HOME=str(home / "data"), XDG_CACHE_HOME=str(home / "cache"))
        os.environ.clear()
        os.environ.update(env)
        reader = tk.Tk(className="TemperFilesTest")
        reader.withdraw()
        reader.update()
        print(f"Testing {binary} on isolated display {os.environ['DISPLAY']}", flush=True)
        log = home / "temper.log"
        with log.open("w") as output:
            proc = sp.Popen([binary, "--no-restore", "--mode", "block"], cwd=work,
                            stdout=output, stderr=sp.STDOUT)
            try:
                exercise(proc, reader, home, work, target)
            except Exception:
                print("Temper output:\n" + log.read_text(errors="replace")[-3000:], file=sys.stderr)
                raise
            finally:
                if proc.poll() is None:
                    proc.terminate()
                    try:
                        proc.wait(timeout=4)
                    except sp.TimeoutExpired:
                        proc.kill()
                        proc.wait()
                reader.destroy()


if __name__ == "__main__":
    main()
