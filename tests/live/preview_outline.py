#!/usr/bin/env python3
"""Check the local preview outline with real GTK, a temporary HOME and private X11.
xvfb-run -a -s '-screen 0 1420x850x24' python3 -B tests/live/preview_outline.py build/temper [--screenshots DIR]
"""
import argparse
import os
from pathlib import Path
import subprocess as sp
import tempfile
import time
import tkinter as tk

GUIDE = """# 城际列车时刻表

按车站和出发日期查询，所有示例均使用本地演示数据。

## 快速开始

在项目目录运行查询，默认列出当天所有班次。

```bash
# 这行是示例注释
python3 railboard.py Kyoto
```

## 车站索引

### 京都

早班快车从 11 号站台发车。

#### 换乘

前往奈良的旅客请在 8 号站台候车。

### 大阪

请提前查看快速列车的站台信息。

#### 换乘

前往神户的旅客请在 5 号站台候车。

## 数据格式

每个车次包含出发时间、目的地与站台号。
"""
CODE = '''"""从本地时刻表筛选车次，按发车时间排序。"""
from dataclasses import dataclass


@dataclass
class Departure:
    station: str
    destination: str
    time: str
    platform: int

    def summary(self):
        return f"{self.time}  {self.destination}  {self.platform} 号站台"


def departures(rows, station):
    matches = [row for row in rows if row.station == station]
    return sorted(matches, key=lambda row: row.time)


def next_train(rows, station, now):
    for train in departures(rows, station):
        if train.time >= now:
            return train


def show_board(rows, station):
    for train in departures(rows, station):
        print(train.summary())
'''


def exercise(proc, reader, home, work, screenshots):
    def wait(test, label):
        end = time.monotonic() + 8
        while proc.poll() is None and time.monotonic() < end:
            reader.update()
            if test():
                return
            time.sleep(.04)
        raise AssertionError(f"{label} timed out, exit={proc.poll()}")

    def xdo(*args):
        return sp.check_output(["xdotool", *map(str, args)], text=True, timeout=12).strip()

    def key(*names):
        xdo("key", "--clearmodifiers", "--delay", 70, *names)
        time.sleep(.18)

    def focus(pattern):
        win = xdo("search", "--onlyvisible", "--sync", "--all", "--pid", proc.pid,
                  "--name", pattern).splitlines()[0]
        xdo("windowfocus", "--sync", win)
        time.sleep(.25)
        return win

    def open_file(file):
        xdo("windowfocus", "--sync", main)
        key("ctrl+l")
        xdo("type", "--clearmodifiers", "--delay", 16, "--", file.name)
        key("Return")
        win = focus("^Local source preview$")
        xdo("windowsize", "--sync", win, 1010, 694)
        xdo("mousemove", 1, 1)
        time.sleep(.4)
        key("alt+o")
        return win

    def clip(key_name, expected):
        reader.clipboard_clear()
        reader.clipboard_append("unchanged")
        reader.update()
        key(key_name)

        def copied():
            try:
                actual = reader.clipboard_get(type="UTF8_STRING")
            except tk.TclError:
                return False
            if actual == "unchanged":
                return False
            assert actual == expected, (key_name, expected, actual)
            return True

        wait(copied, f"{key_name} to copy {expected!r}")

    def shot(win, name):
        if screenshots:
            xdo("mousemove", 1, 1)
            time.sleep(.35)
            sp.run(["import", "-window", win, screenshots / (name + ".png")], check=True, timeout=12)

    main = focus("Temper")
    wait((home / "ready").is_file, "Bash startup")
    key("F6")
    time.sleep(.4)
    guide = work / "guide.md"
    preview = open_file(guide)
    key("Down", "Down", "Down", "Down", "Down", "Down", "Return")
    second = GUIDE[:GUIDE.rindex("#### 换乘")].count("\n") + 1
    shot(preview, "outline-markdown")
    clip("alt+c", f"{guide}:{second}")
    clip("alt+l", "#### 换乘")
    print("PASS Markdown fences and duplicate headings", flush=True)

    # Inserting a line changes the destination. Reload must discard the old rows.
    guide.write_text("\n" + GUIDE)
    key("ctrl+r")
    time.sleep(.4)
    key("Down", "Down", "Down", "Down", "Down", "Down", "Return")
    clip("alt+c", f"{guide}:{second + 1}")
    guide.write_text("No headings in this version.\n")
    key("ctrl+r")
    time.sleep(.4)
    key("alt+o", "Escape")
    wait(lambda: sp.run(["xdotool", "search", "--onlyvisible", "--name", "^Local source preview$"],
                        stdout=sp.DEVNULL, timeout=5).returncode == 1, "empty outline closed by one Escape")
    print("PASS reload updates line numbers and retires an empty outline", flush=True)

    code = work / "railboard.py"
    preview = open_file(code)
    xdo("mousemove", "--window", preview, 122, 241, "click", 1)
    shot(preview, "outline-python")
    target = CODE[:CODE.index("def next_train")].count("\n") + 1
    clip("alt+c", f"{code}:{target}")
    clip("alt+l", "def next_train(rows, station, now):")
    clip("r", "def next_train(rows, station, now):")
    key("Escape", "Escape")
    print("PASS Python single click, copy location, copy line and excerpt", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("--screenshots", type=Path)
    args = parser.parse_args()
    if not __debug__ or "xvfb-run." not in os.environ.get("XAUTHORITY", ""):
        parser.error("Run under xvfb-run -a with assertions enabled")
    binary = args.binary.resolve(strict=True)
    if args.screenshots:
        args.screenshots.mkdir(mode=0o700, parents=True, exist_ok=True)
    keep = ("DISPLAY", "XAUTHORITY", "PATH", "LD_LIBRARY_PATH", "XDG_DATA_DIRS")
    env = {k: os.environ[k] for k in keep if k in os.environ}
    with tempfile.TemporaryDirectory(prefix="outline-") as tmp:
        home = Path(tmp)
        work = home / "railboard"
        work.mkdir()
        (work / "guide.md").write_bytes(GUIDE.replace("\n", "\r\n").encode())
        (work / "railboard.py").write_text(CODE)
        (home / "runtime").mkdir(mode=0o700)
        (home / "config/temper").mkdir(parents=True)
        (home / "config/temper/config.toml").write_text(
            'shell="/bin/bash"\nshow_welcome_on_startup=false\nworkspace_wallpaper=false\n'
            'wallpaper_animation=false\nsidebar_visible=false\ncommand_history_enabled=false\n'
            'eva_companion_enabled=false\nai_enabled=false\n[keybindings]\nopen_files="F6"\n')
        (home / ".bashrc").write_text('unset HISTFILE\nPS1="test $ "\necho ready > "$HOME/ready"\n')
        os.environ.clear()
        os.environ.update(env, HOME=tmp, SHELL="/bin/bash", PWD=str(work), XDG_RUNTIME_DIR=str(home / "runtime"),
                          XDG_CONFIG_HOME=str(home / "config"), XDG_CACHE_HOME=str(home / "cache"),
                          XDG_DATA_HOME=str(home / "data"), XDG_STATE_HOME=str(home / "state"),
                          LC_ALL="C.UTF-8", GTK_A11Y="none", GDK_BACKEND="x11", GSK_RENDERER="cairo",
                          GSETTINGS_BACKEND="memory", G_DEBUG="fatal-criticals", MAGICK_THREAD_LIMIT="1")
        reader = tk.Tk()
        reader.withdraw()
        proc = sp.Popen([binary, "--no-restore", "--mode", "block"], cwd=work)
        try:
            exercise(proc, reader, home, work, args.screenshots)
        finally:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=4)
                except sp.TimeoutExpired:
                    proc.kill()
                    proc.wait()
            reader.destroy()
