#!/usr/bin/env python3
"""Check local PDF preview and reload on private X11. All pages are generated here.

xvfb-run -a -s '-screen 0 1420x850x24' python3 -B tests/live/pdf_preview.py build/temper [--screenshots DIR]
Requires Bash, xdotool, python3-tk, ImageMagick and poppler-utils.
"""
import argparse
import os
from pathlib import Path
import subprocess as sp
import tempfile
import time
import tkinter as tk

WIDTH, HEIGHT = 1010, 790
REVISED = '1a538c'
ROUTES = [
    ('145f77', 'Harbor', 'Pine Island', 'A2', 25),
    ('a34e30', 'Pine Island', 'West Pier', 'B1', 35),
    ('594886', 'West Pier', 'Lighthouse', 'C2', 40),
    ('10735e', 'Lighthouse', 'Harbor', 'D3', 30),
]


def timetable(count, revised=False):
    """Produce a small uncompressed PDF with one color-coded route per page."""
    kids = ' '.join(f'{5 + 2*i} 0 R' for i in range(count))
    objects = ['<< /Type /Catalog /Pages 2 0 R >>',
               f'<< /Type /Pages /Count {count} /Kids [{kids}] >>',
               '<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>',
               '<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica-Bold >>']
    for i, (color, start, end, pier, minutes) in enumerate(ROUTES[:count], 1):
        if revised and i == 3:
            color, pier = REVISED, 'C4'
        tint = ' '.join(f'{v/255:.5f}' for v in bytes.fromhex(color))
        commands = [f'{tint} rg 0 390 800 110 re f', '1 1 1 rg']

        def text(x, y, size, title, font='B'):
            commands.append(f'BT /{font} {size} Tf {x} {y} Td ({title}) Tj ET')

        text(42, 458, 14, 'BAY FERRIES    /    WEEKDAY SERVICE')
        text(42, 414, 30, f'{start} to {end}')
        text(668, 428, 20, f'Route 0{i}')
        commands.append(f'{tint} rg')
        columns = (42, 234, 428, 610)
        for x, title in zip(columns, ['DEPARTURE', 'ARRIVAL', 'BOARD AT', 'CROSSING']):
            text(x, 345, 13, title)
        for j in range(4):
            y = 288 - 55*j
            if not j % 2:
                commands.append(f'0.93 0.95 0.97 rg 30 {y-16} 740 48 re f')
            commands.append('0.10 0.18 0.26 rg')
            cells = [f'{7+j:02}:00', f'{7+j:02}:{minutes}', f'Pier {pier}', f'{minutes} minutes']
            for x, cell in zip(columns, cells):
                text(x, y, 18, cell, 'R')
        commands.append(f'{tint} rg 42 90 716 2 re f')
        text(42, 52, 14, 'Please arrive at the pier 10 minutes before departure.', 'R')
        text(682, 52, 14, f'{i}   /   {count}')
        body = '\n'.join(commands) + '\n'
        objects.extend(['<< /Type /Page /Parent 2 0 R /MediaBox [0 0 800 500] '
                        '/Resources << /Font << /R 3 0 R /B 4 0 R >> >> '
                        f'/Contents {len(objects)+2} 0 R >>',
                        f'<< /Length {len(body)} >>\nstream\n{body}endstream'])
    data = bytearray(b'%PDF-1.4\n')
    offsets = ['0000000000 65535 f ']
    for n, body in enumerate(objects, 1):
        offsets.append(f'{len(data):010} 00000 n ')
        data.extend(f'{n} 0 obj\n{body}\nendobj\n'.encode('ascii'))
    xref = len(data)
    data.extend((f'xref\n0 {len(offsets)}\n' + '\n'.join(offsets) +
                 f'\ntrailer\n<< /Size {len(offsets)} /Root 1 0 R >>\nstartxref\n{xref}\n%%EOF\n').encode())
    return bytes(data)


def exercise(proc, reader, home, source, shots):
    def wait(test, label):
        deadline = time.monotonic() + 12
        while proc.poll() is None and time.monotonic() < deadline:
            reader.update()
            if result := test():
                return result
            time.sleep(.08)
        raise AssertionError(f'Waiting for {label}, exit={proc.poll()}')

    def xdo(*args):
        return sp.check_output(['xdotool', *map(str, args)], text=True, timeout=12).strip()

    def key(*names):
        xdo('key', '--clearmodifiers', '--delay', 65, *names)
        time.sleep(.14)

    def focus(title):
        win = xdo('search', '--onlyvisible', '--sync', '--all', '--pid', proc.pid,
                  '--name', title).splitlines()[0]
        xdo('windowfocus', '--sync', win)
        time.sleep(.2)
        return win

    def screenshot(name):
        if shots:
            time.sleep(.2)
            sp.run(['import', '-window', preview, shots / (name + '.png')], check=True, timeout=10)

    def page(n, revised=False, warning=False, zoom=None):
        # Verify the actual rendering, independently of the page field or status text.
        color = bytes.fromhex(REVISED if revised else ROUTES[n-1][0])

        def displayed():
            pixels = sp.check_output(['import', '-window', preview, '-depth', '8', 'rgb:-'], timeout=10)
            assert len(pixels) == WIDTH * HEIGHT * 3, len(pixels)
            stripe = []
            for y in range(65, HEIGHT//2):
                pos = (y * WIDTH + WIDTH//2) * 3
                if all(abs(pixels[pos+k] - v) <= 3 for k, v in enumerate(color)):
                    stripe.append(y)
            if len(stripe) < 50:
                return False
            top = stripe[0]
            # Each route has a 220-pixel header in the original raster.
            if zoom is not None and abs(stripe[-1] + 1 - top - 220 * zoom) > 4:
                return False
            if warning:
                # The new notice row above the image pushes the retained page
                # down. Its center must contain visible lettering, not just padding.
                if top < normal_top + 6:
                    return False
                for y in range(normal_top - 24, top - 18):
                    row = pixels[y * WIDTH * 3:(y+1) * WIDTH * 3]
                    mid = row[(WIDTH//2-140)*3:(WIDTH//2+140)*3]
                    if len(set(mid[::3])) > 12:
                        return top
                return False
            return top

        return wait(displayed, f'PDF page {n}, warning={warning}')

    def expect_selected(text):
        reader.clipboard_clear()
        reader.clipboard_append('unchanged')
        reader.update()
        key('ctrl+c')

        def copied():
            try:
                return reader.clipboard_get(type='UTF8_STRING') == text
            except tk.TclError:
                return False

        wait(copied, f'page entry has {text!r} selected')

    focus('Temper')
    wait((home / 'ready').is_file, 'isolated Bash startup')
    key('F6')
    time.sleep(.4)
    key('ctrl+l')
    xdo('type', '--clearmodifiers', '--delay', 12, '--', source.name)
    key('Return')
    preview = focus('^Local source preview$')
    xdo('windowsize', '--sync', preview, WIDTH, HEIGHT)
    time.sleep(.25)
    xdo('mousemove', '--window', preview, 100, 30, 'click', 1, 'mousemove', 1, 1)
    normal_top = page(1)
    screenshot('01-timetable')
    for chord, n in [('alt+Page_Down', 2), ('alt+Page_Up', 1), ('alt+End', 4), ('alt+Home', 1)]:
        key(chord)
        page(n)
        if n == 2:
            key('equal')
            page(n, zoom=1)
            key('0')
    print('PASS real PDF pages, Alt+Page Down/Up and Alt+End/Home', flush=True)

    key('ctrl+j')
    expect_selected('1')
    # The image zoom reset shortcut must not swallow zero in the page entry.
    key('0', '3', 'ctrl+a')
    expect_selected('03')
    key('Return')
    page(3)
    key('minus')
    page(3, zoom=.75)
    key('0')
    page(3)
    screenshot('02-route-three')
    assert source.read_bytes() == timetable(4)
    # Wait for a distinct revision at the same page, not the old snapshot.
    source.write_bytes(timetable(4, revised=True))
    key('ctrl+r')
    page(3, revised=True)
    key('ctrl+j')
    screenshot('03-jump')
    expect_selected('3')
    key('Return')
    assert source.read_bytes() == timetable(4, revised=True)
    print('PASS Ctrl+J selected the current page, Enter jumped and Ctrl+R preserved it', flush=True)

    source.write_bytes(b'%PDF-1.4\nbroken document\n%%EOF\n')
    key('ctrl+r')
    page(3, revised=True, warning=True)
    screenshot('04-reload-error')
    source.write_bytes(timetable(2))
    key('ctrl+r')
    assert abs(page(1) - normal_top) < 3, 'reload warning did not clear'
    screenshot('05-shortened')
    key('alt+End')
    page(2)
    key('Escape')
    wait(lambda: sp.run(['xdotool', 'search', '--onlyvisible', '--all', '--pid', str(proc.pid),
                         '--name', '^Local source preview$'], stdout=sp.DEVNULL, timeout=5).returncode == 1,
         'close preview')
    assert source.read_bytes() == timetable(2)
    print('PASS broken PDF retained page 3 with a warning, shorter PDF reset to page 1 of 2', flush=True)


def run(binary, shots, home):
    work = home / 'harbor'
    work.mkdir()
    source = work / 'Weekday ferries.pdf'
    source.write_bytes(timetable(4))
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
        exercise(proc, reader, home, source, shots)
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
        cli.error('Use an isolated xvfb-run display with assertions enabled.')
    if not all(os.access('/usr/bin/' + cmd, os.X_OK) for cmd in ('pdfinfo', 'pdftoppm')):
        cli.error('Install poppler-utils to run the PDF preview test.')
    if args.screenshots:
        args.screenshots.mkdir(mode=0o700, parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='pdf-') as tmp:
        run(args.binary.resolve(strict=True), args.screenshots, Path(tmp))
