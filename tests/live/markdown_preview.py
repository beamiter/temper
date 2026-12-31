#!/usr/bin/env python3
"""Check Markdown source and rendered views in real GTK on private X11.

xvfb-run -a -s '-screen 0 1420x850x24' python3 -B tests/live/markdown_preview.py build/temper [--screenshots DIR]
Requires Bash, xdotool, python3-tk and ImageMagick.
"""
import argparse
import os
from pathlib import Path
import subprocess as sp
import tempfile
import time
import tkinter as tk

CODE = '''# 在本地时刻表中找出下一班船
def next_ferry(times, now):
    departures = [time for time in times if time >= now]

    return min(departures, default="No service")'''

GUIDE = f"""# 海湾渡轮 · Morning ferries

从 **Harbor** 出发前往小岛。以下为 *工作日* 班次，时间均为当地时间。

## 早班时刻表

| Departure | Destination | Pier | Duration |
| --- | --- | --- | --- |
| 07:10 | 松岛 Pine Island | A2 | 25 min |
| 07:30 | 白沙湾 White Bay | B1 | 40 min |
| 08:05 | 灯塔 Lighthouse | A2 | 30 min |

> 登船提示　请在开船前 **10 分钟** 到达码头。

## 下一班船

````python
{CODE}
````

使用 `next_ferry` 查询 Harbor 的下一班渡轮。

## 乘船须知

- [x] 确认目的地与码头
- [ ] 查看当日天气

### 换乘

从松岛栈桥步行到公交站。

### 换乘

在白沙湾下船后可换乘海岸线巴士。
"""

UPDATED_CODE = CODE.replace('下一班船', '下一班船  (CR\r / RTL\u202e)').replace('No service', 'Last ferry has left')
UPDATED = GUIDE.replace('Morning ferries', 'Weekday ferries').replace(CODE, UPDATED_CODE)
TOGGLE = 'ctrl+shift+m'
# Coordinates in the 1010 by 790 preview at 1× scale.
COPY_TEXT = (883, 30)


def exercise(proc, reader, home, guide, shots):
    def wait(test, reason):
        end = time.monotonic() + 8
        while proc.poll() is None and time.monotonic() < end:
            reader.update()
            if test():
                return
            time.sleep(.04)
        raise AssertionError((reason, proc.poll()))

    def xdo(*args):
        return sp.check_output(['xdotool', *map(str, args)], text=True, timeout=10).strip()

    def key(*names):
        xdo('key', '--clearmodifiers', '--delay', 65, *names)
        time.sleep(.18)

    def type_text(text):
        xdo('type', '--clearmodifiers', '--delay', 16, '--', text)
        time.sleep(.16)

    def focus(pattern):
        win = xdo('search', '--onlyvisible', '--sync', '--all', '--pid', proc.pid,
                  '--name', pattern).splitlines()[0]
        xdo('windowfocus', '--sync', win)
        time.sleep(.25)
        return win

    def shot(name):
        if shots:
            xdo('mousemove', 1, 1)
            time.sleep(.3)
            sp.run(['import', '-window', preview, shots / (name + '.png')], check=True, timeout=12)

    def code_button():
        # Font metrics affect every line and table row above the code. Sample
        # the blank part of .md-code-bar, then click the button on that row.
        stripe = sp.check_output(['import', '-window', preview, '-crop', '1x790+800+0',
                                  '-depth', '8', 'rgb:-'], timeout=12)
        bar = bytes.fromhex('223043')
        rows = [i // 3 for i in range(0, len(stripe), 3) if stripe[i:i+3] == bar]
        assert len(rows) >= 20, f'expected a visible code toolbar, got {len(rows)} pixels'
        return (928, rows[len(rows) // 2])

    def clip(action, expected=None):
        marker = 'clipboard untouched'
        reader.clipboard_clear()
        reader.clipboard_append(marker)
        reader.update()
        if isinstance(action, str):
            key(action)
        else:
            xdo('mousemove', '--window', preview, *action, 'click', 1)
            time.sleep(.22)

        def copied():
            try:
                value = reader.clipboard_get(type='UTF8_STRING')
            except tk.TclError:
                return False
            if expected is not None and value == marker:
                return False
            assert value == (marker if expected is None else expected), (action, expected, value)
            return True

        wait(copied, f'clipboard check for {action}')

    def displayed(text):
        return text.replace('\r', r'\u{000D}').replace('\u202e', r'\u{202E}')

    def find(term):
        key('ctrl+f', 'ctrl+a')
        type_text(term)
        key('ctrl+Home')

    def check_match(text, term, last=False):
        pos = text.rindex(term) if last else text.index(term)
        line = text.count('\n', 0, pos) + 1
        column = pos - text.rfind('\n', 0, pos)
        clip('alt+c', f'{guide}:{line}:{column}')
        clip('alt+l', text.split('\n')[line - 1])

    focus('Temper')
    wait((home / 'ready').is_file, 'Bash startup')
    key('F6')
    time.sleep(.4)
    key('ctrl+l')
    type_text(guide.name)
    key('Return')
    preview = focus('^Local source preview$')
    xdo('windowsize', '--sync', preview, 1010, 790)
    xdo('mousemove', 1, 1)
    time.sleep(.45)
    shot('01-source')
    clip('alt+c', f'{guide}:1')
    key('Delete')  # The selected first line is read-only.
    clip('alt+l', GUIDE.splitlines()[0])
    key(TOGGLE)
    shot('02-rendered')
    clip('alt+c')
    clip('alt+l')
    clip(code_button(), CODE)
    clip(COPY_TEXT, GUIDE)
    assert guide.read_bytes() == GUIDE.replace('\n', '\r\n').encode()
    print('PASS original source, rendered controls, exact code and complete Markdown copy', flush=True)

    find('Harbor')
    check_match(GUIDE, 'Harbor')
    key('F3')
    shot('03-source-search')
    check_match(GUIDE, 'Harbor', last=True)
    key('shift+F3')
    check_match(GUIDE, 'Harbor')
    key('Escape')
    key(TOGGLE)
    clip('alt+l')
    key('ctrl+g', 'ctrl+a')
    type_text('9-11')
    key('Return')
    clip('alt+c', f'{guide}:9-11')
    clip('alt+l', '\n'.join(GUIDE.splitlines()[8:11]))
    print('PASS Find, F3 in both directions, Unicode columns and Go to source range', flush=True)

    xdo('mousemove', '--window', preview, 635, 30, 'click', 1)  # Rendered button
    clip('alt+c')
    key('alt+o')
    shot('04-rendered-outline')
    key('Down', 'Down', 'Down', 'Down', 'Down', 'Return')
    second = GUIDE[:GUIDE.rindex('### 换乘')].count('\n') + 1
    clip('alt+c', f'{guide}:{second}')
    clip('alt+l', '### 换乘')
    key('Escape')
    print('PASS Outline skipped the fenced heading and selected the second identical source heading', flush=True)

    key(TOGGLE)
    guide.write_text(UPDATED)
    key('ctrl+r')
    time.sleep(.55)
    shot('05-reloaded')
    clip('alt+c')
    last_button = code_button()
    clip(last_button, displayed(UPDATED_CODE))
    clip(COPY_TEXT, displayed(UPDATED))
    find('Last ferry')
    check_match(UPDATED, 'Last ferry')
    key('Escape')
    key(TOGGLE)
    guide.rename(guide.with_suffix('.moved'))
    key('ctrl+r')
    time.sleep(.55)
    shot('06-unavailable')
    key(TOGGLE)
    check_match(UPDATED, 'Last ferry')
    clip(last_button)  # A failed read retires the rendered card, keeping the source snapshot.
    key('Escape')
    wait(lambda: sp.run(['xdotool', 'search', '--onlyvisible', '--all', '--pid', str(proc.pid), '--name',
                         '^Local source preview$'], stdout=sp.DEVNULL, timeout=5).returncode == 1,
         'preview close')
    print('PASS reload kept rendered mode, refreshed copy and search, retired unavailable content', flush=True)


def run(binary, shots, home):
    work = home / 'ferries'
    work.mkdir()
    guide = work / 'guide.md'
    guide.write_bytes(GUIDE.replace('\n', '\r\n').encode())
    (home / 'runtime').mkdir(mode=0o700)
    (home / 'config/temper').mkdir(parents=True)
    (home / 'config/temper/config.toml').write_text(
        'shell="/bin/bash"\nshow_welcome_on_startup=false\nworkspace_wallpaper=false\n'
        'wallpaper_animation=false\nsidebar_visible=false\ncommand_history_enabled=false\n'
        'eva_companion_enabled=false\nai_enabled=false\n[keybindings]\nopen_files="F6"\n')
    (home / '.bashrc').write_text('unset HISTFILE\nPS1="demo $ "\necho ready > "$HOME/ready"\n')
    keep = ('DISPLAY', 'XAUTHORITY', 'PATH', 'LD_LIBRARY_PATH', 'XDG_DATA_DIRS')
    env = {k: os.environ[k] for k in keep if k in os.environ}
    os.environ.clear()
    os.environ.update(env, HOME=str(home), SHELL='/bin/bash', PWD=str(work), XDG_RUNTIME_DIR=str(home / 'runtime'),
                      XDG_CONFIG_HOME=str(home / 'config'), XDG_CACHE_HOME=str(home / 'cache'),
                      XDG_DATA_HOME=str(home / 'data'), XDG_STATE_HOME=str(home / 'state'),
                      LC_ALL='C.UTF-8', GTK_A11Y='none', GDK_BACKEND='x11', GSK_RENDERER='cairo',
                      GSETTINGS_BACKEND='memory', G_DEBUG='fatal-criticals', MAGICK_THREAD_LIMIT='1')
    reader = tk.Tk()
    reader.withdraw()
    proc = sp.Popen([binary, '--no-restore', '--mode', 'block'], cwd=work)
    try:
        exercise(proc, reader, home, guide, shots)
    finally:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=4)
            except sp.TimeoutExpired:
                proc.kill()
                proc.wait()
        reader.destroy()


if __name__ == '__main__':
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('binary', type=Path)
    cli.add_argument('--screenshots', type=Path)
    args = cli.parse_args()
    if not __debug__ or 'xvfb-run.' not in os.environ.get('XAUTHORITY', ''):
        cli.error('Use a fresh xvfb-run display and enable assertions.')
    if args.screenshots:
        args.screenshots.mkdir(mode=0o700, parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='markdown-') as tmp:
        run(args.binary.resolve(strict=True), args.screenshots, Path(tmp))
