#!/usr/bin/env python3
"""Check input-only notebook pages and formatted local JSON on private X11.
xvfb-run -a -s '-screen 0 1420x850x24' python3 -B tests/live/notebook_preview.py build/temper [--screenshots DIR]
Requires Bash, xdotool and python3-tk. Optional screenshots require ImageMagick.
"""
import argparse
import json
import os
from pathlib import Path
import subprocess as sp
import tempfile
import time
import tkinter as tk

HIDDEN = 'NEVER-COPY-THIS-OUTPUT'
MANIFEST = {'route': '松岛', 'schedule': {'pier': 'A2', 'minutes': 25, 'departures': ['07:00', '08:00']},
            'accessible': True, 'notes': None}
FEATURE = {'type': 'Feature', 'properties': MANIFEST,
           'geometry': {'type': 'Point', 'coordinates': [121.5, 31.25]}}


def notebook(revised=False):
    cells = []

    def cell(kind, source):
        item = {'cell_type': kind, 'source': source, 'metadata': {'note': HIDDEN}}
        if kind == 'code':
            item.update(execution_count=17, outputs=[{'output_type': 'stream', 'name': 'stdout', 'text': HIDDEN}])
        elif kind == 'markdown':
            item['attachments'] = {'notes.txt': {'text/plain': HIDDEN}}
        cells.append(item)

    for i, stop in enumerate(['松岛', '白沙湾', '灯塔', '南港', '东岸'], 1):
        cell('markdown', [f'## 航线 {i:02}  /  {stop}\r', '\n工作日早班船余票统计'])
        cell('code', [f'seats = [120, 108, {90+i}]\n', 'available = sum(seats)'])
        cell('raw', f'Pier A{i}   /   07:00   08:00   09:00')
        cell('code', f'print("{stop}", available)')
    cell('markdown', '# 末班渡轮  /  Last ferry')
    cell('code', ['from datetime import datetime, timedelta\n', 'crossing = timedelta(minutes=25)'])
    cell('raw', '出发码头 A2   /   目的地 松岛')
    last = '21:30' if revised else '20:00'
    cell('code', [f'departure = datetime.strptime("{last}", "%H:%M")\n', 'arrival = departure + crossing'])
    cell('markdown', '## 到达时间  /  Arrival')
    cell('code', 'print(arrival.strftime("%H:%M"))')
    return {'nbformat': 4, 'nbformat_minor': 4, 'metadata': {'note': HIDDEN}, 'cells': cells}


def displayed(book, page):
    cells = book['cells'][(page - 1) * 20:page * 20]
    return '\n\n'.join(f"[{c['cell_type']}]\n" + ''.join(c['source']) for c in cells).replace('\r\n', '\n')


def exercise(proc, reader, home, work, shots):
    def wait(test, reason):
        end = time.monotonic() + 8
        while proc.poll() is None and time.monotonic() < end:
            reader.update()
            if test():
                return
            time.sleep(.05)
        raise AssertionError((reason, proc.poll()))

    def xdo(*args):
        return sp.check_output(['xdotool', *map(str, args)], text=True, timeout=12).strip()

    def key(*names):
        xdo('key', '--clearmodifiers', '--delay', 65, *names)
        time.sleep(.18)

    def focus(title):
        win = xdo('search', '--onlyvisible', '--sync', '--all', '--pid', proc.pid,
                  '--name', title).splitlines()[0]
        xdo('windowfocus', '--sync', win)
        time.sleep(.24)
        return win

    def open_file(path):
        xdo('windowfocus', '--sync', main)
        key('ctrl+l')
        xdo('type', '--clearmodifiers', '--delay', 16, '--', path.name)
        key('Return')
        win = focus('^Local source preview$')
        xdo('windowsize', '--sync', win, 1070, 730)
        xdo('mousemove', 1, 1)
        time.sleep(.5)
        return win

    def close():
        key('Escape')
        wait(lambda: sp.run(['xdotool', 'search', '--onlyvisible', '--all', '--pid', str(proc.pid),
                             '--name', '^Local source preview$'], stdout=sp.DEVNULL, timeout=5).returncode == 1,
             'close preview')

    def shot(name):
        if shots:
            xdo('mousemove', 1, 1)
            time.sleep(.25)
            sp.run(['import', '-window', preview, shots / (name + '.png')], check=True, timeout=12)

    def copy(expected, shortcut=None):
        reader.clipboard_clear()
        reader.clipboard_append('unchanged')
        reader.update()
        if shortcut:
            key(shortcut)
        else:
            # Copy page / Copy text, at 1070x730 and default scale.
            xdo('mousemove', '--window', preview, 945, 30, 'click', 1)
            time.sleep(.2)

        def check():
            try:
                actual = reader.clipboard_get(type='UTF8_STRING')
            except tk.TclError:
                return False
            if actual == 'unchanged' and actual != expected:
                return False
            assert HIDDEN not in actual, 'notebook output, metadata or attachment was exposed'
            assert actual == expected, (shortcut, expected[:120], actual[:120], len(expected), len(actual))
            return True

        wait(check, 'copy of the displayed content')

    def reload(book):
        path.write_text(json.dumps(book, ensure_ascii=False))
        key('ctrl+r')
        time.sleep(.48)

    main = focus('Temper')
    wait((home / 'ready').is_file, 'Bash startup')
    key('F6')
    time.sleep(.45)
    path = work / 'ferries.ipynb'
    original = notebook()
    path.write_text(json.dumps(original, ensure_ascii=False))
    preview = open_file(path)
    shot('01-notebook')
    copy(displayed(original, 1))
    copy('unchanged', 'alt+c')  # The generated preview has no raw source coordinates.
    key('alt+Page_Down')
    time.sleep(.35)
    shot('02-last-ferry')
    copy(displayed(original, 2))
    key('ctrl+f', 'Escape', 'ctrl+a')
    copy(displayed(original, 2), 'ctrl+c')
    print('PASS 26 mixed input cells, exact pages 1-20 and 21-26, button and selection copy', flush=True)

    # A malformed source on page one invalidates the whole revision. Page two
    # contains a valid change, which must stay invisible until the repair.
    damaged = notebook(revised=True)
    damaged['cells'][0]['source'] = [None]
    reload(damaged)
    shot('03-invalid-notebook')
    copy(displayed(original, 2))
    key('ctrl+j')
    copy('2', 'ctrl+c')
    repaired = notebook(revised=True)
    reload(repaired)
    shot('04-repaired')
    copy(displayed(repaired, 2))
    key('alt+Home')
    time.sleep(.35)
    copy(displayed(repaired, 1))
    assert json.loads(path.read_text()) == repaired
    close()
    print('PASS invalid off-page cell kept the last input snapshot, repair updated the same page', flush=True)

    for name, data in [('route.json', MANIFEST), ('pier.geojson', FEATURE)]:
        path = work / name
        raw = json.dumps(data, separators=(',', ':'))
        path.write_text(raw)
        preview = open_file(path)
        shot(path.stem)
        copy(json.dumps(data, ensure_ascii=False, indent=2))
        assert path.read_text() == raw
        close()
    print('PASS JSON and GeoJSON pretty printing, Unicode escapes and read-only originals', flush=True)


def run(binary, shots, home):
    work = home / 'ferries'
    work.mkdir()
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
        exercise(proc, reader, home, work, shots)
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
    if (not __debug__ or 'xvfb-run.' not in os.environ.get('XAUTHORITY', '')
            or not os.environ.get('DISPLAY', '').startswith(':')):
        cli.error('Use a fresh xvfb-run display and enable assertions.')
    if args.screenshots:
        args.screenshots.mkdir(mode=0o700, parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='notebook-') as tmp:
        run(args.binary.resolve(strict=True), args.screenshots, Path(tmp))
