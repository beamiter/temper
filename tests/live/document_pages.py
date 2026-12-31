#!/usr/bin/env python3
"""Browse locally converted documents in real GTK with a private X11 and temporary HOME.
xvfb-run -a -s '-screen 0 1420x850x24' python3 -B tests/live/document_pages.py build/temper [--screenshots DIR]
Requires Bash, xdotool and python3-tk. PNGs also require ImageMagick.
"""
import argparse
import csv
import json
import os
from pathlib import Path
import subprocess as sp
import tempfile
import time
import tkinter as tk
import unicodedata

HEADER = ('航班', '出发地', '目的地', '码头', '启航', '到达', '分钟', '座位', '余票', '票价',
          '车位', '单车', '轻食', 'WiFi', '检票', '状态', '船名', '航线', '登船口', '服务台', '登船提示')
STOPS = ('松岛', '白沙湾', '灯塔', '南港', '东岸', '小渔村')
VESSELS = ('海鸥号', '极光号', '春潮号', '海风号')
LOG = [f'07:{i // 60:02}:{i % 60:02}   SYNC   LOG{i:03}   {STOPS[i % 6]}   '
       f'route=coast-{i % 6 + 1:02}   records={100 + i % 71}   elapsed={80 + i % 97:3} ms   OK'
       for i in range(1, 633)]
JSONL = [json.dumps({'trip': f'F{i:03}', 'stop': STOPS[i % 6], 'seats': i % 79 + 4}, ensure_ascii=False)
         for i in range(1, 107)]


def record(i):
    def clock(t):
        return f'{t // 60:02}:{t % 60:02}'

    start = 360 + 4 * (i - 1)
    duration = 20 + 5 * (i % 6)
    return (f'F{i:03}', '海港', STOPS[i % 6], f'A{i % 4 + 1}', clock(start), clock(start + duration),
            str(duration), '180', str(i * 11 % 132 + 20), str(duration + 5), str(i % 8), '有',
            '有' if i % 2 else '无', '有', clock(start - 10), '准点', VESSELS[i % 4],
            f'Coast {i % 6 + 1}', f'Gate {i % 4 + 1}', f'Desk {i % 3 + 1}',
            '携带船票, 提前到港\n请在开船前 10 分钟检票')


def displayed(i, more=False):
    # Known column widths for this fixture, in monospace cells. The last
    # field on continuation pages contains both a comma and a quoted LF.
    fields = record(i)
    if more:
        fields = (fields[0], *fields[16:])
        widths = (4, 6, 7, 6, 6, 0)
    else:
        fields = fields[:16]
        widths = (4, 6, 6, 4, 5, 5, 4, 4, 4, 4, 4, 4, 4, 4, 5, 4)

    def pad(text, width):
        text = text.replace('\n', ' ↵ ')
        size = sum(2 if unicodedata.east_asian_width(c) in 'WF' else 1 for c in text)
        return text + ' ' * (width - size)

    return ' │ '.join(map(pad, fields, widths)).rstrip()


def timetable(path, rows):
    with path.open('w', encoding='utf-8-sig', newline='') as stream:
        writer = csv.writer(stream)
        writer.writerow(HEADER)
        writer.writerows(record(i) for i in range(1, rows + 1))


def exercise(proc, reader, home, work, shots):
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
        time.sleep(.2)

    def type_text(text):
        xdo('type', '--clearmodifiers', '--delay', 22, '--', text)
        time.sleep(.22)

    def focus(title):
        win = xdo('search', '--onlyvisible', '--sync', '--all', '--pid', proc.pid,
                  '--name', title).splitlines()[0]
        xdo('windowfocus', '--sync', win)
        time.sleep(.25)
        return win

    def open_file(name):
        xdo('windowfocus', '--sync', main)
        key('ctrl+l')
        type_text(name)
        key('Return')
        win = focus('^Local source preview$')
        xdo('windowsize', '--sync', win, 1070, 730)
        xdo('mousemove', 1, 1)
        time.sleep(.55)
        return win

    def shot(name):
        if shots:
            time.sleep(.35)
            sp.run(['import', '-window', preview, shots / (name + '.png')], check=True, timeout=12)

    def clip(shortcut, expected=None):
        marker = 'unchanged'
        reader.clipboard_clear()
        reader.clipboard_append(marker)
        reader.update()
        key(shortcut)

        def copied():
            try:
                value = reader.clipboard_get(type='UTF8_STRING')
            except tk.TclError:
                return False
            if expected is not None and value == marker:
                return False
            assert value == (marker if expected is None else expected), (shortcut, expected, value)
            return True

        wait(copied, shortcut)

    def find(term):
        key('ctrl+f', 'ctrl+a')
        type_text(term)
        key('ctrl+Home')

    def turn(action):
        key(action)
        time.sleep(.4)

    def current_page(n):
        key('ctrl+j')
        clip('ctrl+c', str(n))

    def jump(n):
        key('ctrl+j')
        type_text(str(n))
        turn('Return')

    def close_search_and_preview():
        key('Escape', 'Escape')
        wait(lambda: sp.run(['xdotool', 'search', '--onlyvisible', '--all', '--pid', str(proc.pid),
                             '--name', '^Local source preview$'], stdout=sp.DEVNULL, timeout=5).returncode == 1,
             'preview closed')

    main = focus('Temper')
    wait((home / 'ready').is_file, 'Bash startup')
    key('F6')
    time.sleep(.45)
    schedule = work / 'sailings.csv'
    preview = open_file(schedule.name)
    find('F008')
    shot('01-ferry-table')
    clip('alt+l', displayed(8))
    clip('alt+c')  # Converted cells have no trustworthy source location.
    turn('alt+Page_Down')
    shot('02-more-columns')
    clip('alt+l', displayed(8, True))
    current_page(2)
    turn('alt+Page_Up')
    clip('alt+l', displayed(8))
    find('F207')  # A search must not move to the page containing this record.
    current_page(1)
    jump(3)
    clip('alt+l', displayed(207))
    turn('alt+End')
    shot('03-last-columns')
    clip('alt+l', displayed(207, True))
    current_page(4)
    # An incomplete export invalidates the whole snapshot, even if it ends
    # beyond the selected rows. A failed page change must restore page four.
    edited = schedule.read_bytes().replace(b'Gate 4', b'Gate 9')
    schedule.write_bytes(edited + b'F216,"still writing')
    turn('alt+Page_Up')
    current_page(4)
    clip('alt+l', displayed(207, True))
    clip('alt+c')
    shot('06-csv-last-preview')
    schedule.write_bytes(edited)
    turn('ctrl+r')
    current_page(4)
    clip('alt+l', displayed(207, True).replace('Gate 4', 'Gate 9'))
    timetable(schedule, 36)
    turn('ctrl+r')  # Page four disappeared. Reload should show page one.
    current_page(1)
    find('F008')
    clip('alt+l', displayed(8))
    close_search_and_preview()
    print('PASS CSV page groups, quoted LF, page-local search, failed turn, edits and shrink', flush=True)

    preview = open_file('arrivals.log')
    turn('alt+End')
    find('LOG608')
    shot('04-log-tail')
    clip('alt+l', LOG[607])
    clip('alt+c')
    current_page(3)
    turn('alt+Home')
    find('LOG300')
    clip('alt+l', LOG[299])
    jump(2)
    find('LOG301')
    clip('alt+l', LOG[300])
    close_search_and_preview()
    print('PASS 632 CRLF log lines, Home, End, direct page entry and the 300/301 boundary', flush=True)

    # A failed first read must not expose the partial file as source. The
    # same preview can retry once a complete snapshot is available.
    manifest = work / 'manifest.jsonl'
    preview = open_file(manifest.name)
    clip('alt+l')
    clip('alt+c')
    records = '\n \t\n'.join(JSONL) + '\n'
    manifest.write_text(records)
    turn('ctrl+r')
    current_page(1)
    find('F100')
    clip('alt+l', '    "trip": "F100",')
    turn('alt+Page_Down')
    find('F101')
    shot('05-json-lines')
    clip('alt+l', '    "trip": "F101",')
    clip('alt+c')
    with manifest.open('a') as stream:
        stream.write('{"incomplete":')
    turn('ctrl+r')
    clip('alt+l', JSONL[100])  # One incomplete line falls back to this raw page.
    # Unlike a malformed JSON record, binary data cannot be displayed. Keep
    # the last successful unformatted page, never an invalid replacement.
    manifest.write_bytes(b'bad snapshot\0')
    turn('ctrl+r')
    current_page(2)
    clip('alt+l', JSONL[100])
    clip('alt+c')
    shot('07-jsonl-last-preview')
    manifest.write_text(records.replace('F101', 'F901'))
    turn('ctrl+r')
    current_page(2)
    find('F901')
    clip('alt+l', '    "trip": "F901",')
    manifest.write_text('\n'.join(JSONL[:4]))
    turn('ctrl+r')
    find('F004')
    shot('08-jsonl-shortened')
    clip('alt+l', '    "trip": "F004",')
    clip('alt+c')
    key('Escape', 'ctrl+a')
    clip('ctrl+c', json.dumps([json.loads(row) for row in JSONL[:4]], ensure_ascii=False, indent=2))
    key('Escape')
    print('PASS JSONL retry, page boundary, raw fallback, rejected binary, edits and shrink', flush=True)


def run(binary, shots, home):
    work = home / 'ferries'
    work.mkdir()
    timetable(work / 'sailings.csv', 215)
    (work / 'arrivals.log').write_bytes('\r\n'.join(LOG).encode())
    (work / 'manifest.jsonl').write_bytes(b'partial record\0')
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
    if not __debug__ or 'xvfb-run.' not in os.environ.get('XAUTHORITY', ''):
        cli.error('Use a fresh xvfb-run display and enable assertions.')
    if args.screenshots:
        args.screenshots.mkdir(mode=0o700, parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='documents-') as tmp:
        run(args.binary.resolve(strict=True), args.screenshots, Path(tmp))
