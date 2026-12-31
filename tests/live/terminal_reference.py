#!/usr/bin/env python3
"""Exercise Ctrl+click on actual VTE output in a private X11 display.
xvfb-run -a -s '-screen 0 1420x850x24' python3 -B tests/live/terminal_reference.py build/temper
Requires Bash, xdotool, python3-tk and default GTK font scale.
"""
import os
from pathlib import Path
import shlex
import subprocess as sp
import sys
import tempfile
import time
import tkinter as tk

assert 'xvfb-run.' in os.getenv('XAUTHORITY', ''), 'Use a private xvfb-run display'
target = Path(sys.argv[1]).resolve()
tokens = ['README.md:2', 'report.json:02', 'Makefile', '"./Weekday flights.csv"',
          "'./Weekday flights.csv':2", './flights.csv#L2', './flights.csv:0', 'example.com:80',
          'ssh://example.com/README.md', 'https://example.com/README.md']


def exercise(proc, home, project):
    reader = tk.Tk()
    reader.withdraw()

    def xdo(*args):
        return sp.check_output(['xdotool', *map(str, args)], timeout=8, text=True).strip()

    def visible(title):
        args = ['xdotool', 'search', '--onlyvisible', '--all', '--pid', str(proc.pid), '--name', title]
        result = sp.run(args, stdout=sp.PIPE, timeout=5, text=True)
        return result.stdout.splitlines()

    def focus(title):
        win = xdo('search', '--onlyvisible', '--sync', '--all', '--pid', proc.pid, '--name', title)
        xdo('windowfocus', '--sync', win)
        time.sleep(.15)
        return win

    def hit(row, x=55):
        xdo('windowfocus', '--sync', main)
        xdo('mousemove', '--window', main, x, 71 + 19 * row, 'keydown', 'Control_L', 'click', 1,
            'keyup', 'Control_L')
        time.sleep(.2)

    def copied(expected, *args):
        reader.clipboard_clear()
        reader.clipboard_append('before')
        reader.update()
        xdo(*args)
        # The first command may run while the initial read is pending.
        # Retry only a read-only shortcut, never a pointer click.
        end = time.monotonic() + 6
        while time.monotonic() < end:
            time.sleep(.15)
            reader.update()
            try:
                actual = reader.clipboard_get(type='UTF8_STRING')
            except tk.TclError:
                continue
            if actual != 'before':
                assert actual == expected, (expected, actual)
                return
            if args[0] == 'key':
                xdo(*args)
        raise AssertionError(('clipboard did not change', expected))

    def preview(row, name, x=55, line=0, suffix=''):
        hit(row, x)
        win = focus('^Local source preview$')
        copied(str(project / (name + suffix)), 'mousemove', '--window', win, 625, 30, 'click', 1)
        xdo('mousemove', '--window', win, 720, 30, 'click', 1)
        time.sleep(.4)
        if line:
            copied(name + (', two' if line == 2 else ', one'), 'key', 'alt+l')
        xdo('key', 'Escape')
        time.sleep(.15)
        assert not visible('^Local source preview$')
        print('PASS', tokens[row], x, flush=True)

    main = focus('Temper')
    for _ in range(150):
        if (home / 'ready').exists():
            break
        time.sleep(.04)
    assert (home / 'ready').exists()
    time.sleep(.35)
    preview(0, 'README.md', line=2, suffix=':2')
    preview(1, 'report.json', line=2, suffix=':02')
    preview(2, 'Makefile', line=1)
    preview(3, 'Weekday flights.csv')
    preview(3, 'Weekday flights.csv', 165)
    preview(4, 'Weekday flights.csv', 165, 2)
    preview(5, 'flights.csv', line=2, suffix='#L2')
    (project / 'report.json:02').write_text('report.json:02, one\n')
    preview(1, 'report.json:02', line=1)
    for row in (6, 7, 8):
        hit(row)
        assert not visible('^Local source preview$|^Open in browser')
    hit(9, 180)
    focus('^Open in browser')
    assert not visible('^Local source preview$')
    assert proc.poll() is None
    reader.destroy()
    print('PASS malformed location, host:port, unsupported scheme and HTTPS confirmation')


with tempfile.TemporaryDirectory() as tmp:
    home = Path(tmp)
    project = home / 'data'
    project.mkdir()
    (home / 'runtime').mkdir(mode=0o700)
    (home / 'config/temper').mkdir(parents=True)
    (home / 'config/temper/config.toml').write_text(
        'shell="/bin/bash"\nshow_welcome_on_startup=false\nworkspace_wallpaper=false\n'
        'wallpaper_animation=false\nsidebar_visible=false\ncommand_history_enabled=false\n'
        'eva_companion_enabled=false\nai_enabled=false\n')
    (home / '.bashrc').write_text(
        'unset HISTFILE\nPS1="probe $ "\nprintf "%s\\n" ' + shlex.join(tokens) + '\necho yes > "$HOME/ready"\n')
    for name in ('README.md', 'report.json', 'Makefile', 'Weekday flights.csv', 'Weekday', 'flights.csv'):
        (project / name).write_text(f'{name}, one\n{name}, two\n{name}, three\n')
    env = {k: os.environ[k] for k in ('DISPLAY', 'XAUTHORITY', 'PATH', 'LD_LIBRARY_PATH', 'XDG_DATA_DIRS')
           if k in os.environ}
    env.update(HOME=str(home), SHELL='/bin/bash', PWD=str(project), XDG_RUNTIME_DIR=str(home / 'runtime'),
               XDG_CONFIG_HOME=str(home / 'config'), XDG_CACHE_HOME=str(home / 'cache'),
               XDG_DATA_HOME=str(home / 'data-local'), XDG_STATE_HOME=str(home / 'state'), LC_ALL='C.UTF-8',
               GTK_A11Y='none', GDK_BACKEND='x11', GSK_RENDERER='cairo', GSETTINGS_BACKEND='memory',
               G_DEBUG='fatal-criticals')
    app = sp.Popen([target, '--mode', 'shell', '--no-restore'], cwd=project, env=env)
    try:
        exercise(app, home, project)
    finally:
        app.terminate()
        app.wait(timeout=8)
