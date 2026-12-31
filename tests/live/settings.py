"""Check color overrides in a real GTK 4 window using Debian 13 with default fonts.

xvfb-run -a -s '-screen 0 1280x720x24' python3 tests/live/settings.py build/temper

Requires Bash, xdotool, Python 3.11+ and ImageMagick. Screenshots use only
this disposable profile. Pass --screenshots DIR to keep the captures.
"""

import argparse
import os
from pathlib import Path
import subprocess as sp
import tempfile
import time
import tomllib

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("binary", type=Path)
parser.add_argument("--screenshots", type=Path)
args = parser.parse_args()
binary = args.binary.resolve()
colors = dict(foreground='#ffeeaa', background='#302640', cursor='#ff6688', cursor_foreground='#102030')

with tempfile.TemporaryDirectory(prefix='settings-') as temp:
    home = Path(temp)
    shots = args.screenshots.resolve() if args.screenshots else home / 'shots'
    shots.mkdir(exist_ok=True, parents=True)
    project = home / 'workspace'
    project.mkdir()
    (home / 'run').mkdir(mode=0o700)
    cfg = home / 'config/temper/config.toml'
    cfg.parent.mkdir(parents=True)
    cfg.write_text('''show_welcome_on_startup=false
terminal_mode="block"
shell="/bin/bash"
wallpaper_animation=false
workspace_wallpaper=false
eva_companion_enabled=false
ai_enabled=false
[keybindings]
toggle_settings="F5"
''')
    (home / '.bashrc').write_text('PS1="test $ "\n')
    env = dict(os.environ, HOME=temp, XDG_CACHE_HOME=str(home / "cache"),
               XDG_CONFIG_HOME=str(home / 'config'), XDG_DATA_HOME=str(home / 'data'),
               XDG_STATE_HOME=str(home / 'state'), XDG_RUNTIME_DIR=str(home / 'run'),
               GSK_RENDERER='cairo', GTK_A11Y='none', G_DEBUG='fatal-criticals', GDK_BACKEND='x11')
    for key in ('TEMPER_CONFIG', 'EVA_COMPANION_SOCKET', 'JTERM_REMOTE', 'DBUS_SESSION_BUS_ADDRESS'):
        env.pop(key, None)
    proc = sp.Popen([binary, '--no-restore', project], cwd=project, env=env)

    def xdo(*args):
        return sp.check_output(['xdotool', *map(str, args)], text=True, timeout=12, env=env).strip()

    def wait(check):
        end = time.monotonic() + 12
        while time.monotonic() < end and proc.poll() is None:
            if check():
                return
            time.sleep(.06)
        raise AssertionError(f'timeout, return code {proc.poll()}')

    def focus(win):
        xdo('windowraise', win, 'windowfocus', '--sync', win)
        time.sleep(.15)

    def win(title):
        w = xdo('search', '--onlyvisible', '--sync', '--all', '--pid', proc.pid, '--name', title).splitlines()[0]
        focus(w)
        return w

    def key(name):
        xdo('key', '--clearmodifiers', name)
        time.sleep(.14)

    def click(x, y):
        xdo('mousemove', '--window', settings, x, y, 'click', 1, 'mousemove', 2, 2)
        time.sleep(.12)

    def photo(w, name, bg=None):
        time.sleep(.35)
        img = shots / (name + '.png')
        sp.run(['import', '-window', w, img], check=True, timeout=10, env=env)
        # This pixel lies in the empty bottom-right part of the terminal.
        if bg:
            actual = sp.check_output(['convert', img, '-format', '%[hex:p{1055,644}]', 'info:'], text=True)
            print(name, actual, flush=True)
            assert actual.lower().startswith(bg[1:]), (name, actual, bg)

    def open_settings(first=False):
        focus(main)
        key('F5')
        w = win('^Settings$')
        if first:
            photo(w, 'top')
        # Keep the pointer away from the spin buttons during scrolling.
        xdo('mousemove', '--window', w, 191, 380, 'click', '--repeat', 14, '--delay', 15, 5)
        time.sleep(.4)
        return w

    def color(y, value):
        click(356, y)
        key('ctrl+a')
        xdo('type', '--clearmodifiers', '--delay', 10, '--', value)

    def read():
        return tomllib.loads(cfg.read_text())

    try:
        main = win('Temper')
        hist = home/'state/temper/history.jsonl'
        time.sleep(.6)
        for word in ('one', 'two', 'three'):
            cmd = 'echo ' + word
            xdo('type', '--delay', 20, '--', cmd)
            key('Return')
            wait(lambda: hist.exists() and cmd in hist.read_text())
            time.sleep(.4)
        photo(main, 'plain', '#111820')
        settings = open_settings(True)
        photo(settings, 'bottom')
        click(545, 255)
        color(367, 'bogus')
        click(562, 608)
        photo(settings, 'invalid')
        assert 'block_compact' not in read()
        for y, val in zip((367, 414, 454, 498), colors.values()):
            color(y, val)
        photo(settings, 'edited')
        click(562, 608)
        wait(lambda: read().get('colors') == colors)
        assert read()['block_compact'] and read()['max_visible_blocks'] == 200
        focus(main)
        photo(main, 'compact', colors['background'])
        # No resize between Apply, Reload and restoring the theme.
        cfg.write_text(cfg.read_text().replace('#302640', '#143957'))
        key('ctrl+shift+r')
        photo(main, 'reloaded', '#143957')
        settings = open_settings()
        photo(settings, 'saved')
        click(305, 541)
        click(545, 255)
        photo(settings, 'cleared')
        click(562, 608)
        wait(lambda: 'colors' not in read() and read()['block_compact'] is False)
        focus(main)
        photo(main, 'restored', '#111820')
        print('Block spacing control and four colors saved. Reload and reset applied without resizing.')
    finally:
        if proc.poll() is None:
            proc.terminate()
            proc.wait(timeout=5)
