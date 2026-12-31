#!/usr/bin/env python3
"""Check GTK image zoom and transparency with a synthetic PNG on private X11.
xvfb-run -a -s '-screen 0 1420x850x24' python3 -B tests/live/image_preview.py build/temper [--screenshots DIR]
Requires Bash, xdotool and ImageMagick. Use the default display scale and theme.
"""
import argparse
import os
from pathlib import Path
import subprocess as sp
import tempfile
import time

WIDTH, HEIGHT = 1010, 790
# A unique, opaque 80 px sun is a ruler even when only part of the image is visible.
SUN = bytes.fromhex('ffb550')
SCENE = """
fill '#ffb550' circle 152,106 192,106
fill '#c5e4f5c0' roundrectangle 275,160 500,184 12,12 roundrectangle 360,125 550,149 12,12
roundrectangle 600,210 690,222 6,6 roundrectangle 982,102 1119,125 12,12
fill '#86a7c9bc' polygon 0,255 90,221 185,272 245,230 396,336 532,244 740,352 880,290 1140,324 1140,470 0,470
fill '#58769e' polygon 0,368 182,320 305,355 399,307 666,407 722,360 1140,412 1140,500 0,500
fill '#1e94ab' rectangle 0,418 1140,640
fill '#64d1c7' roundrectangle 45,461 261,478 9,9 roundrectangle 280,504 516,521 9,9
roundrectangle 111,574 341,591 9,9 roundrectangle 592,451 684,463 6,6
fill '#304468' polygon 490,640 575,540 652,521 703,437 798,400 970,397 1038,431 1140,420 1140,640
fill '#182b4b' polygon 685,640 780,520 875,540 984,452 1140,464 1140,640
fill '#60cdb5' polygon 705,436 768,372 875,357 975,379 1039,432 932,405 808,427
fill '#f8eacf' polygon 803,386 825,161 900,161 920,386
fill '#f07557' polygon 819,225 827,155 899,155 905,225
polygon 807,336 814,280 910,280 916,336
fill '#182b4b' rectangle 816,102 908,172 rectangle 797,155 927,176 rectangle 850,340 875,386
fill '#ffda73' rectangle 827,113 859,155 rectangle 866,113 897,155
fill '#f07557' polygon 802,102 862,49 922,102
fill '#f8eacf' polygon 347,451 431,451 431,299 polygon 448,451 511,451 448,351
fill '#213753' polygon 327,462 532,462 502,488 351,488
"""
# Toolbar coordinates at 1×. The entire preview is captured for pixel checks.
MINUS, FIT, PLUS, GRID = 31, 74, 575, 623
CENTER = (500, 370)


def exercise(proc, home, source, shots):
    def xdo(*args):
        return sp.check_output(['xdotool', *map(str, args)], text=True, timeout=10).strip()

    def key(*names):
        xdo('key', '--clearmodifiers', '--delay', 65, *names)
        time.sleep(.2)

    def focus(title):
        win = xdo('search', '--onlyvisible', '--sync', '--all', '--pid', proc.pid,
                  '--name', title).splitlines()[0]
        xdo('windowfocus', '--sync', win)
        time.sleep(.25)
        return win

    def click(x):
        xdo('mousemove', '--window', preview, x, 70, 'click', 1)
        time.sleep(.2)

    def double():
        xdo('mousemove', '--window', preview, *CENTER, 'click', '--repeat', 2, '--delay', 85, 1)
        time.sleep(.3)

    def wheel(button):
        xdo('mousemove', '--window', preview, *CENTER, 'keydown', 'Control_L',
            'click', button, 'keyup', 'Control_L')
        time.sleep(.25)

    def picture(percent=None, name=None, grid=None):
        xdo('mousemove', 1, 1)
        time.sleep(.12)
        data = sp.check_output(['import', '-window', preview, '-depth', '8', 'rgb:-'], timeout=12)
        assert len(data) == WIDTH * HEIGHT * 3, len(data)
        if shots and name:
            sp.run(['convert', '-size', f'{WIDTH}x{HEIGHT}', '-depth', '8', 'rgb:-',
                    shots / (name + '.png')], input=data, check=True, timeout=12)
        # Locate the sun in real window pixels, independent of GTK labels or shortcuts.
        stride = WIDTH * 3
        top = data.find(SUN * 3)
        bottom = data.rfind(SUN * 3)
        assert top >= 0, ('sun missing', percent)
        y = (top // stride + bottom // stride) // 2
        row = data[y * stride:(y + 1) * stride]
        left = row.index(SUN * 3) // 3
        right = row.rindex(SUN * 3) // 3 + 3
        x = (left + right) // 2
        width = right - left
        if percent is None:
            assert 64 <= width <= 72, ('Fit', width)
        else:
            assert abs(width - 80 * percent / 100) <= 4, (percent, width)
        if grid is not None:
            # Transparent sky, 100% scale. The checkerboard disappears independently
            # of image geometry and of the opaque sun.
            region = ((j * WIDTH + i) * 3 for i in range(x - 126, x - 66)
                      for j in range(y - 86, y - 26))
            colors = {data[n:n + 3] for n in region}
            assert (len(colors) > 1) == grid, ('Grid', grid, len(colors))
        return x, y, width

    focus('Temper')
    end = time.monotonic() + 8
    while not (home / 'ready').is_file():
        assert proc.poll() is None and time.monotonic() < end, 'Bash startup'
        time.sleep(.05)
    key('F6')
    time.sleep(.4)
    key('ctrl+l')
    xdo('type', '--clearmodifiers', '--delay', 16, '--', source.name)
    key('Return')
    preview = focus('^Local source preview$')
    xdo('windowsize', '--sync', preview, WIDTH, HEIGHT)
    time.sleep(.5)
    fit = picture()
    xdo('mousemove', '--window', preview, 400, 30, 'click', 1)  # Clear initial path selection.
    click(FIT)
    assert picture(name='01-fit') == fit
    double()
    actual = picture(100, '02-grid', grid=True)
    click(GRID)
    assert picture(100, '03-no-grid', grid=False) == actual
    click(GRID)
    assert picture(100, grid=True) == actual
    click(PLUS)
    picture(125)
    double()
    assert picture() == fit
    print('PASS Fit, double-click to actual size and back from 125%, transparent Grid on/off', flush=True)

    click(MINUS)
    picture(75)
    for percent in (50, 25, None):
        key('KP_Subtract')
        picture(percent)
    for action, percent in [('equal', 100), ('plus', 125), ('KP_Add', 150), ('equal', 200), ('equal', 400)]:
        key(action)
        picture(percent)
    key('plus')
    before = picture(400)
    print('PASS discrete zoom levels, Fit below 25%, keyboard, keypad and 400% ceiling', flush=True)

    move = ('mousemove', '--window', preview)
    xdo(*move, *CENTER, 'mousedown', 1, *move, 480, 355, 'sleep', .06,
        *move, 430, 320, 'sleep', .06, 'mouseup', 1)
    time.sleep(.25)
    after = picture(400, '04-pan')
    assert after[0] < before[0] - 40 and after[1] < before[1] - 25, (before, after)
    click(GRID)
    assert picture(400) == after
    key('0')
    assert picture() == fit
    wheel(4)
    picture(100)
    wheel(5)
    picture(75)
    key('minus')
    picture(50)
    key('0')
    assert picture(name='05-fit-no-grid') == fit
    key('Escape')
    assert proc.poll() is None
    assert sp.run(['xdotool', 'search', '--onlyvisible', '--all', '--pid', str(proc.pid), '--name',
                   '^Local source preview$'], stdout=sp.DEVNULL, timeout=5).returncode == 1
    print('PASS drag, Ctrl+wheel, minus and reset', flush=True)


def run(binary, shots, home):
    work = home / 'coast'
    work.mkdir()
    source = work / 'lighthouse.png'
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
    sp.run(['convert', '-size', '1140x640', 'xc:none', '-draw', SCENE, 'PNG32:' + str(source)],
           check=True, timeout=10)
    original = source.read_bytes()
    proc = sp.Popen([binary, '--no-restore', '--mode', 'block'], cwd=work)
    try:
        exercise(proc, home, source, shots)
        assert source.read_bytes() == original
    finally:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=4)
            except sp.TimeoutExpired:
                proc.kill()
                proc.wait()


if __name__ == '__main__':
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('binary', type=Path)
    cli.add_argument('--screenshots', type=Path)
    args = cli.parse_args()
    if not __debug__ or 'xvfb-run.' not in os.environ.get('XAUTHORITY', ''):
        cli.error('Use a fresh xvfb-run display and enable assertions.')
    if args.screenshots:
        args.screenshots.mkdir(mode=0o700, parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='image-') as tmp:
        run(args.binary.resolve(strict=True), args.screenshots, Path(tmp))
