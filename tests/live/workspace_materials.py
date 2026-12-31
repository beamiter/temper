#!/usr/bin/env python3
"""Exercise the standalone read-only Workspace browser with a synthetic v2 host.
Requires Xvfb, xdotool, Bash and python3-tk. Optional screenshots use ImageMagick.
xvfb-run -a python3 -B tests/live/workspace_materials.py build/temper [--screenshots DIR]
"""
import argparse
import os
from pathlib import Path
import subprocess as sp
import tempfile
import time
import tkinter as tk

from workspace_host import WorkspaceHost

TITLE = '^Workspace · Saved materials$'
PALETTE = '^Command palette$'
LOAD = ['ReadMission']
OPEN = ['InspectNative', 'ReadContext', 'ReadReviewedContext']
VERIFY = ['InspectNative', 'ReadReviewedContext']


def expected(host):
    notes = ('goal', 'completed', 'remaining', 'constraints')
    context = host.context
    total = sum(len(context[field].encode()) for field in notes)
    total += sum(len((m['label'] + m['text']).encode()) for m in context['materials'])
    return (f'Workspace task   {host.task_id}\nRun   {host.run_id}\nDirectory   {host.cwd}\n'
            f'Project revision   7\nSource sequence   19\nRepository   {host.cwd}\n\n'
            f'Saved materials   ·   {total} text bytes\nProject   summit\n'
            f'Conversation   {host.conversation}\nSaved revision   3\n\n'
            'Goal\nCheck the altitude ceiling.\n\nCompleted\nUpdated the weather station.\n\n'
            'Remaining\nReview the boundary test.\n\nConstraints\nLocal fixtures only.\n\n'
            'Material 1   ·   Diff\nID   change\nLabel   Altitude limit\nAuthored material\n'
            'Coverage   Complete saved material\nText   ·   11 bytes\n-7000\n+9000\n\n'
            'Material 2   ·   Log\nID   run\nLabel   验证记录\n'
            f'Source conversation   {host.conversation}\nSource event   turn:1\nSource revision   rev1\n'
            'Coverage   Partial (truncated)\nText   ·   11 bytes\n9000 m\tPASS')


def xdo(*args):
    return sp.check_output(['xdotool', *map(str, args)], text=True, timeout=10).strip()


def key(name):
    xdo('key', '--clearmodifiers', name)
    time.sleep(.14)


def type_text(text):
    xdo('type', '--clearmodifiers', '--delay', 17, '--', text)
    time.sleep(.18)


def exercise(proc, host, home, reader, shots, safe):
    def find(pattern):
        args = ['xdotool', 'search', '--onlyvisible', '--all', '--pid', str(proc.pid), '--name', pattern]
        # A transient may disappear between XQueryTree and XGetWindowAttributes.
        # Do not treat a failed search as evidence that a dialog has closed.
        for attempt in range(4):
            result = sp.run(args, text=True, capture_output=True, timeout=10)
            if result.returncode == 0:
                return result.stdout.splitlines()
            if result.returncode == 1 and not result.stderr.strip():
                return []
            if 'BadWindow' not in result.stderr or attempt == 3:
                raise AssertionError((pattern, result.returncode, result.stderr))
            time.sleep(.05)

    def wait(check, name):
        deadline = time.monotonic() + 9
        while proc.poll() is None and time.monotonic() < deadline:
            if result := check():
                return result
            time.sleep(.06)
        raise AssertionError((name, proc.poll(), host.calls))

    def focus(pattern):
        win = wait(lambda: find(pattern), pattern)[0]
        xdo('windowfocus', '--sync', win)
        time.sleep(.23)
        return win

    def palette():
        key('ctrl+shift+p')
        pal = focus(PALETTE)
        type_text('Workspace materials')
        key('Return')
        return pal

    previous = host.calls.copy()
    main = focus('Temper')
    if safe:
        pal = palette()
        assert pal in find(PALETTE) and not find(TITLE) and previous == host.calls
        key('Escape')
        print('PASS safe mode excludes the Workspace action', flush=True)
        return
    wait((home / 'ready').is_file, 'Bash startup')
    palette()
    win = focus(TITLE)
    plan = []

    def check(*methods):
        plan.extend(methods)
        wait(lambda: len(host.calls) >= len(plan), 'Workspace commands')
        time.sleep(.21)
        assert host.calls == plan, (host.calls, plan)

    def shot(name, target=None):
        if shots:
            xdo('mousemove', 1, 1)
            time.sleep(.16)
            sp.run(['import', '-window', target or win, shots / f'{name}.png'], check=True, timeout=12)

    def copied(task_id=False):
        reader.clipboard_clear()
        reader.clipboard_append('unchanged')
        reader.update()
        x, y = (490, 560) if task_id else (515, 325)
        xdo('mousemove', '--window', win, x, y, 'click', 1)
        if not task_id:
            key('ctrl+a')
            key('ctrl+c')
        time.sleep(.12)
        reader.update()
        return reader.clipboard_get(type='UTF8_STRING')

    def filter_tasks(term):
        key('ctrl+f')
        type_text(term)
        key('Return')

    assert not host.calls
    catalog = '^Workspace .*Missions$'
    key('ctrl+l')
    check('MissionList')
    chooser = focus(catalog)
    shot('00a-missions', chooser)
    type_text('not-a-match')
    key('Return')
    assert find(catalog)
    check()
    key('ctrl+a')
    type_text('DEMO/FORMATTER')
    shot('00b-filter', chooser)
    host.mission['revision'] += 1
    key('Return')
    check(*LOAD)
    assert not find(catalog)
    focus(TITLE)
    shot('00c-changed')
    xdo('mousemove', '--window', win, 100, 210, 'click', 1)
    check()
    host.mission['revision'] -= 1
    key('ctrl+l')
    check('MissionList')
    focus(catalog)
    type_text('altitude')
    key('Return')
    check(*LOAD)
    focus(TITLE)
    filter_tasks('SUMMIT')
    check(*OPEN)
    assert copied() == expected(host)
    key('ctrl+l')
    check('MissionList')
    focus(catalog)
    key('Escape')
    focus(TITLE)
    check()
    assert copied() == expected(host)
    catalog_rows = host.catalog
    host.catalog = []
    key('ctrl+l')
    check('MissionList')
    chooser = focus(catalog)
    key('Return')
    assert find(catalog)
    check()
    key('Escape')
    focus(TITLE)
    host.catalog = catalog_rows
    assert copied(True) == host.task_id
    print('PASS mission search, revision change, empty catalog, Escape preserves selection', flush=True)
    key('Escape')
    wait(lambda: not find(TITLE), 'closed after catalog')
    xdo('windowfocus', '--sync', main)
    key('F6')
    win = focus(TITLE)
    type_text(host.project)
    key('Return')
    check(*LOAD)
    shot('01-tasks')
    filter_tasks('not-in-project')
    check()
    filter_tasks('SUMMIT')
    check(*OPEN)
    shot('02-materials')
    assert (actual := copied()) == expected(host), repr(actual)
    assert (actual := copied(True)) == host.task_id, actual
    key('ctrl+r')
    check(*VERIFY)
    xdo('mousemove', '--window', win, 515, 325, 'click', 1)
    key('ctrl+End')
    shot('03-verified')
    assert copied() == expected(host)
    print('PASS filter, task identity, exact saved metadata and source recheck', flush=True)

    host.changed = True
    key('ctrl+r')
    check(*VERIFY)
    shot('04-changed')
    assert copied() == copied(True) == 'unchanged'
    key('ctrl+r')
    check()
    print('PASS changed material with identical revision clears the selection', flush=True)

    host.changed = False
    host.paused = True
    key('F5')
    check(*LOAD)
    shot('05-waiting')
    key('space')  # Cancel has keyboard focus during an outstanding load.
    wait(host.cancelled.is_set, 'cancelled request disconnected')
    shot('06-cancelled')
    host.paused = False
    key('F5')
    check(*LOAD)
    filter_tasks(host.task_id[:8])
    check(*OPEN)
    assert copied() == expected(host)
    print('PASS cancellation closes the socket and a fresh load succeeds', flush=True)
    key('Escape')
    wait(lambda: not find(TITLE), 'browser closed')
    xdo('windowfocus', '--sync', main)
    key('F6')  # Confirm the configured action works before testing its private-tab guard.
    focus(TITLE)
    key('Escape')
    wait(lambda: not find(TITLE), 'browser closed')
    xdo('windowfocus', '--sync', main)
    key('F4')
    wait(lambda: xdo('getwindowname', main).startswith('Private '), 'private tab')
    key('F6')
    assert not find(TITLE)
    check()
    print('PASS private tab refuses Workspace materials', flush=True)


def run(args):
    binary = args.binary.resolve(strict=True)
    if args.screenshots:
        args.screenshots.mkdir(mode=0o700, parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='temper-materials-') as tmp:
        home = Path(tmp).resolve()
        for path in ['runtime', 'config/temper', 'cache', 'data', 'state']:
            (home / path).mkdir(mode=0o700, parents=True)
        (home / '.bashrc').write_text('unset HISTFILE\nPS1="demo $ "\ntouch "$HOME/ready"\n')
        (home / 'config/temper/config.toml').write_text(
            'shell="/bin/bash"\nshow_welcome_on_startup=false\nworkspace_wallpaper=false\n'
            'wallpaper_animation=false\ncommand_history_enabled=false\neva_companion_enabled=false\n'
            'ai_enabled=false\nsidebar_visible=false\n[keybindings]\nbrowse_workspace_materials="F6"\n'
            'toggle_tab_privacy="F4"\n')
        with WorkspaceHost(home, extra=True) as host:
            keep = ('DISPLAY', 'XAUTHORITY', 'PATH', 'LD_LIBRARY_PATH', 'XDG_DATA_DIRS')
            env = {k: os.environ[k] for k in keep if k in os.environ}
            env.update(HOME=str(home), PWD=host.cwd, SHELL='/bin/bash', LC_ALL='C.UTF-8',
                       GTK_A11Y='none', G_DEBUG='fatal-criticals', GDK_BACKEND='x11', GSK_RENDERER='cairo',
                       GSETTINGS_BACKEND='memory', XDG_RUNTIME_DIR=str(home / 'runtime'),
                       XDG_CONFIG_HOME=str(home / 'config'), XDG_CACHE_HOME=str(home / 'cache'),
                       XDG_DATA_HOME=str(home / 'data'), XDG_STATE_HOME=str(home / 'state'), **host.env)
            os.environ.clear()
            os.environ.update(env, MAGICK_THREAD_LIMIT='1')
            reader = tk.Tk()
            reader.withdraw()
            for safe in (False, True):
                flags = ['--safe-mode'] if safe else ['--mode', 'unified', '--no-restore']
                proc = sp.Popen([binary, *flags], env=env, cwd=host.cwd)
                try:
                    exercise(proc, host, home, reader, args.screenshots, safe)
                finally:
                    if proc.poll() is None:
                        proc.terminate()
                        try:
                            proc.wait(timeout=5)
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
    run(args)
