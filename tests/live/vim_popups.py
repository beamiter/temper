#!/usr/bin/env python3
"""Check Vim 9 splits, popup and completion in GTK with Xvfb and ImageMagick.
xvfb-run -a -s '-screen 0 1420x850x24' python3 -B tests/live/vim_popups.py build/temper --screenshots DIR
"""
import argparse
import os
from pathlib import Path
import subprocess as sp
import tempfile
import time

MODEL = '''"""山间气象站 · 每小时更新一次"""

from dataclasses import dataclass


@dataclass(frozen=True)
class Reading:
    station: str
    altitude: int
    temperature: float
    humidity: int
    wind_speed: float

    def summary(self) -> str:
        return f"{self.station} · {self.altitude} m"


def latest() -> Reading:
    return Reading(
        station="黄山 · 光明顶",
        altitude=1860,
        temperature=16.5,
        humidity=82,
        wind_speed=4.2,
    )
'''

DISPLAY = '''"""观测简报 · 日出时段"""

from weather import Reading, latest


def conditions(data: Reading) -> str:
    if data.wind_speed >= 12:
        return "大风"
    if data.humidity >= 90:
        return "有雾"
    return "晴朗"


def render() -> None:
    data = latest()
    print(data.summary())
    print(conditions(data))
    print(f"{data.temperature:.1f} °C")
'''

CONFIG = """shell = "/bin/bash"
font = "Noto Sans Mono 13"
theme = "tokyo-night"
show_welcome_on_startup = false
workspace_wallpaper = false
wallpaper_animation = false
command_history_enabled = false
eva_companion_enabled = false
ai_enabled = false
sidebar_visible = false

[colors]
background = "#131d2d"
"""

# Keep GUI and terminal colors intentionally different. The marker
# backgrounds below can only come from the GTK/Pango renderer.
VIMRC = r"""
set nocompatible noswapfile viminfo= nomodeline hidden ttimeout ttimeoutlen=50
set splitright nowrap number numberwidth=4 laststatus=2 noshowcmd noruler
set statusline=\ %t\ %m%=%l:%c
set fillchars=eob:\ ,vert:│
set completeopt=menuone,noselect
set notermguicolors background=dark
syntax on
hi Normal guifg=#dbe7f3 guibg=#131d2d
hi LineNr ctermfg=8
hi NonText ctermfg=8
hi VertSplit cterm=NONE ctermfg=8 ctermbg=NONE
hi StatusLine cterm=bold ctermfg=0 ctermbg=6
hi StatusLineNC cterm=NONE ctermfg=7 ctermbg=8
hi Comment guifg=#88a6c7 gui=italic
hi Statement guifg=#f3a3cb gui=bold
hi PreProc guifg=#beaaef
hi Function guifg=#8abcff gui=bold
hi Type guifg=#87e0dc
hi String guifg=#afdc9f
hi Constant guifg=#ffbd84
hi Number guifg=#ffbd84
hi Identifier guifg=#dfe8f5
hi Special guifg=#edb176
hi Pmenu guibg=#304564 guifg=#ecf4ff ctermbg=24
hi PmenuSel guibg=#6ee3ca guifg=#112437 gui=bold ctermbg=130
hi PmenuSbar guibg=#455577 ctermbg=24
hi PmenuThumb guibg=#eab77b ctermbg=130
hi Guide guibg=#28465c guifg=#e0f1ff ctermbg=23
hi Model guibg=#233852 guifg=#83d5ff gui=bold
func! Setup()
    syntax keyword Model Reading
    vsplit dashboard.py
    setlocal syntax=python
    syntax keyword Model Reading
    call cursor(16, 17)
    call writefile(['ready'], $HOME . '/ready')
endfunc
let g:fields = [
    \ {'word':'station',     'menu':'str     站点名称'},
    \ {'word':'altitude',    'menu':'int     海拔高度'},
    \ {'word':'temperature', 'menu':'float   气温 °C'},
    \ {'word':'humidity',    'menu':'int     相对湿度'},
    \ {'word':'wind_speed',  'menu':'float   风速 m/s'},
    \ {'word':'summary()',   'menu':'str     站点摘要'}]
func! Help()
    let p = screenpos(win_getid(), 16, 16)
    call popup_create(['  Reading.summary() -> str         ',
                     \ '  返回站点名称和海拔高度。        ',
                     \ '  例如：黄山 · 光明顶 · 1860 m   '],
                     \ {'line':p.row-5,'col':p.col+8,'highlight':'Guide'})
endfunc
au VimEnter * call Setup()
nnoremap <F6> <Cmd>call Help()<CR>
nnoremap <F7> <Cmd>call popup_clear() <Bar> call cursor(18, 19)<CR>
inoremap <F8> <Cmd>set pumheight=4<CR>
inoremap <C-L> <Cmd>call complete(col('.'), g:fields)<CR>
"""

def capture(binary, shots, home):
    for directory in ('config/gtk-4.0', 'config/temper', 'runtime', 'summit'):
        (home / directory).mkdir(parents=True, mode=0o700)
    (home / 'config/gtk-4.0/settings.ini').write_text('[Settings]\ngtk-enable-animations=false\n')
    (home / 'config/temper/config.toml').write_text(CONFIG)
    (home / '.vimrc').write_text(VIMRC)
    project = home / 'summit'
    (project / 'weather.py').write_text(MODEL)
    (project / 'dashboard.py').write_text(DISPLAY)
    keep = ('DISPLAY', 'XAUTHORITY', 'PATH', 'LD_LIBRARY_PATH', 'VIMRUNTIME', 'XDG_DATA_DIRS')
    env = {k: os.environ[k] for k in keep if k in os.environ}
    env.update(HOME=str(home), PWD=str(project), SHELL='/bin/bash', LC_ALL='C.UTF-8',
               MAGICK_THREAD_LIMIT='1', OMP_THREAD_LIMIT='1',
               GTK_A11Y='none', G_DEBUG='fatal-criticals', GDK_BACKEND='x11', GSK_RENDERER='cairo',
               GSETTINGS_BACKEND='memory', XDG_RUNTIME_DIR=str(home / 'runtime'),
               XDG_CONFIG_HOME=str(home / 'config'), XDG_CACHE_HOME=str(home / 'cache'),
               XDG_DATA_HOME=str(home / 'data'), XDG_STATE_HOME=str(home / 'state'))
    proc = sp.Popen([binary, '--ide', project / 'weather.py', '--no-restore'], env=env, cwd=project)

    def xdo(*args):
        return sp.check_output(['xdotool', *map(str, args)], text=True, timeout=12, env=env).strip()

    def key(*keys):
        for name in keys:
            xdo('key', '--clearmodifiers', '--delay', 28, name)
            time.sleep(.15)

    def check(stage, guide=False, menu=False, selected=False, save=False, bar=None):
        deadline = time.monotonic() + 9
        while True:
            time.sleep(.2)
            png = sp.check_output(['import', '-window', win, 'png:-'], env=env, timeout=8)
            rgb = sp.check_output(['convert', 'png:-', '-depth', '8', 'rgb:-'], env=env, input=png, timeout=8)
            split = bytes.fromhex('233852')
            stride = 3 * int.from_bytes(png[16:20], 'big')
            left = sum(rgb[i:i+stride//2].count(split) for i in range(0, len(rgb), stride))
            right = rgb.count(split) - left
            counts = [rgb.count(bytes.fromhex(code)) for code in ('28465c', '304564', '6ee3ca')]
            grip, track = (bytes.fromhex(code) for code in ('eab77b', '455577'))
            bar_ok = grip * 5 not in rgb and track * 5 not in rgb
            if bar:
                grip_y = rgb.find(grip * 5) // stride
                track_y = rgb.find(track * 5) // stride
                bar_ok = (min(grip_y, track_y) >= 0 and min(rgb.count(grip), rgb.count(track)) > 80
                          and (grip_y < track_y if bar == 'first' else grip_y > track_y))
            if bar_ok and min(left, right) > 300 and [n > 900 for n in counts] == [guide, menu, selected]:
                if save:
                    (shots / (stage + '.png')).write_bytes(png)
                print(f'PASS {stage} native split pixels {left}/{right}, popup/menu/selection {counts}', flush=True)
                return
            if time.monotonic() > deadline:
                (shots / 'failure.png').write_bytes(png)
                raise AssertionError((stage, left, right, counts))

    try:
        win = xdo('search', '--sync', '--onlyvisible', '--all', '--pid', proc.pid, '--name', 'Temper').splitlines()[0]
        xdo('windowsize', '--sync', win, 1400, 828)
        xdo('windowfocus', '--sync', win)
        xdo('mousemove', 1415, 845)
        deadline = time.monotonic() + 12
        while not (home / 'ready').exists():
            assert proc.poll() is None and time.monotonic() < deadline, 'Vim did not open both files'
            time.sleep(.08)
        key('ctrl+w', 'equal')
        check('split')
        key('F6')
        check('vim-popup', guide=True, save=True)
        key('F7', 'c', 'e', 'ctrl+l')
        check('menu', menu=True)
        key('ctrl+n', 'ctrl+n', 'ctrl+n')
        check('vim-completion', menu=True, selected=True, save=True)
        key('ctrl+e', 'F8', 'ctrl+l')
        check('vim-first-page', menu=True, bar='first', save=True)
        key(*(['ctrl+n'] * 6))
        check('vim-last-page', menu=True, selected=True, bar='last', save=True)
        key('ctrl+n')
        check('vim-last-unselected', menu=True, bar='last', save=True)
        key('ctrl+e', 'Escape')
        check('dismissed')
    finally:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=6)
            except sp.TimeoutExpired:
                proc.kill()
                proc.wait()

if __name__ == '__main__':
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('binary', type=Path)
    cli.add_argument('--screenshots', required=True, type=Path)
    args = cli.parse_args()
    if not __debug__ or 'xvfb-run.' not in os.environ.get('XAUTHORITY', ''):
        cli.error('Run under xvfb-run with an isolated 1420x850 display')
    args.screenshots.mkdir(mode=0o700, parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='temper-vim-menu-') as tmp:
        capture(args.binary.resolve(strict=True), args.screenshots.resolve(), Path(tmp))
