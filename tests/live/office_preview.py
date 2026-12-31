#!/usr/bin/env python3
"""Check local Office documents and EPUB chapters on private X11.
xvfb-run -a -s '-screen 0 1420x850x24' python3 -B tests/live/office_preview.py build/temper [--screenshots DIR]
Requires Bash, xdotool and python3-tk. Optional screenshots require ImageMagick.
"""
import argparse
import zipfile
import os
from pathlib import Path
import subprocess as sp
import tempfile
import time
import tkinter as tk

HIDDEN = 'SKIPPED-CONTENT'


def package(path, members):
    with zipfile.ZipFile(path, 'w', compression=zipfile.ZIP_DEFLATED) as z:
        for member, data in members.items():
            z.writestr(member, data)
        z.writestr('media/sound.bin', HIDDEN)
    return path.read_bytes()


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
            assert HIDDEN not in actual, 'undisplayed document content was exposed'
            assert actual == expected, (shortcut, expected[:120], actual[:120], len(expected), len(actual))
            return True

        wait(check, 'copy of the displayed content')

    main = focus('Temper')
    wait((home / 'ready').is_file, 'Bash startup')
    key('F6')
    time.sleep(.45)

    path = work / 'timetable.xlsx'
    cells = '<row><c t="s"><v>0</v></c><c t="s"><v>1</v></c><c t="s"><v>2</v></c></row>'
    for i in range(12):
        cells += (f'<row><c t="inlineStr"><is><t>F{i+1:03}</t></is></c>'
                  f'<c t="inlineStr"><is><t>{i+7:02}:30</t></is></c>'
                  f'<c><f>120-ROW()*3</f><v>{114-i*3}</v></c></row>')
    members = {
        'xl/workbook.xml': '<workbook xmlns:r="urn:r"><sheets><sheet name="渡轮余票" r:id="trips"/>'
                           '<sheet name="备注" r:id="notes"/></sheets></workbook>',
        'xl/_rels/workbook.xml.rels': '<Relationships><Relationship Id="notes" Target="worksheets/sheet1.xml"/>'
                                      '<Relationship Id="trips" Target="worksheets/sheet2.xml"/></Relationships>',
        'xl/worksheets/sheet1.xml': '<sheet><row><c t="inlineStr"><is><t>服务台 B1</t></is></c></row></sheet>',
        'xl/worksheets/sheet2.xml': '<sheet><sheetData>' + cells + '</sheetData></sheet>',
        'xl/sharedStrings.xml': '<sst><si><t>航班</t></si><si><t>出发</t></si><si><t>余票</t></si></sst>',
    }
    original = package(path, members)
    preview = open_file(path)
    shot('01-workbook')
    expected = "'渡轮余票'\n\n航班 │ 出发  │ 余票\n─────┼───────┼─────"
    expected += ''.join(f'\nF{i+1:03} │ {i+7:02}:30 │ {114-i*3}' for i in range(12))
    copy(expected)
    key('alt+Page_Down')
    time.sleep(.45)
    copy("'备注'\n\n服务台 B1")
    assert original == path.read_bytes()
    close()
    print('PASS spreadsheet order, shared strings, inline strings and cached values', flush=True)

    path = work / 'boarding.pptx'
    members = {
        'ppt/presentation.xml': '<p xmlns:r="urn:r"><sldId id="1" r:id="b"/><sldId id="2" r:id="a"/></p>',
        'ppt/_rels/presentation.xml.rels': '<Relationships><Relationship Id="a" Target="slides/slide1.xml"/>'
                                           '<Relationship Id="b" Target="/ppt/slides/slide2.xml"/></Relationships>',
        'ppt/slides/slide1.xml': '<s><p><t>Last crossing</t></p><p><t>21:10</t></p></s>',
        'ppt/slides/slide2.xml': '<s><p><t>登船</t><t>须知</t></p><p><t>请提前十分钟到达码头。</t></p></s>',
    }
    package(path, members)
    preview = open_file(path)
    copy('登船须知\n请提前十分钟到达码头。')
    key('alt+End')
    time.sleep(.45)
    copy('Last crossing\n21:10')
    path.write_bytes(b'Incomplete download')
    key('ctrl+r')
    time.sleep(.45)
    shot('02-last-slide')
    copy('Last crossing\n21:10')
    members['ppt/slides/slide1.xml'] = '<s><p><t>Last crossing</t></p><p><t>21:30</t></p></s>'
    package(path, members)
    key('ctrl+r')
    time.sleep(.45)
    copy('Last crossing\n21:30')
    close()
    print('PASS slide order, broken package retention and same-page repair', flush=True)

    path = work / 'guide.epub'
    members = {
        'META-INF/container.xml': '<c><rootfile full-path="text/book.opf"/></c>',
        'text/book.opf': '<o><item id="a" href="one.xhtml"/><item id="b" href="two%20stops.xhtml"/>'
                         '<spine><itemref idref="b"/><itemref idref="a"/></spine></o>',
        'text/one.xhtml': '<html><body><h2>白沙湾</h2><p>码头 B1</p></body></html>',
        'text/two stops.xhtml': '<html><body><h2>港口与小岛</h2><p>海港至<b>松岛</b>用时 25 分钟。</p></body></html>',
        'text/skip.xhtml': f'<body><p>{HIDDEN}</p></body>',
    }
    package(path, members)
    preview = open_file(path)
    copy('港口与小岛\n海港至松岛用时 25 分钟。')
    shot('03-chapter')
    key('ctrl+j', '2', 'Return')
    time.sleep(.45)
    copy('白沙湾\n码头 B1')
    close()
    path = work / 'guide.docm'
    package(path, {'word/document.xml': '<d><p><t>码头 </t><t>A2</t></p><p><t>07:30</t></p></d>',
                   'word/vbaProject.bin': HIDDEN})
    preview = open_file(path)
    copy('码头 A2\n07:30')
    close()
    print('PASS EPUB spine, nested text and DOCM paragraphs', flush=True)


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
    with tempfile.TemporaryDirectory(prefix='office-') as tmp:
        run(args.binary.resolve(strict=True), args.screenshots, Path(tmp))
