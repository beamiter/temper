#!/usr/bin/env python3
"""Read a synthetic Codex project in an isolated display. Requires xdotool and python3-tk.
xvfb-run -a -s '-screen 0 1420x850x24' python3 -B tests/live/codex_files.py build/temper
Optional --real uses the installed Codex app-server in a fresh HOME and CODEX_HOME.
Optional --screenshots DIR uses ImageMagick.
"""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess as sp
import tempfile
import time
import tkinter as tk


THREAD = '01951211-2654-70ac-92e2-2505fb6c4393'
TURN = '01951211-2670-7b3a-8b21-c59cc43ca310'
QUESTION = "Where is the altitude check in src/weather.cpp:7?"
ANSWER = "See `src/weather.cpp:8:2` and `tests/range.cpp:12`."

SERVER = r'''#!/usr/bin/env python3
import json, os, sys, time
from pathlib import Path
home = Path(os.environ['HOME'])
project = home / 'summit'
assert sys.argv[1] == 'app-server'
header = dict(id='demo29', name='山间气象站   ·   Altitude validation', cwd=str(project), updatedAt=1798538700)
for line in sys.stdin:
    req = json.loads(line)
    method = req['method']
    with (home / 'methods').open('a') as log:
        print(method, file=log)
    if method == 'initialize':
        result = {'userAgent': 'fixture'}
    elif method == 'initialized':
        continue
    elif method == 'thread/list':
        assert req['params']['cwd'] == str(project)
        if (home / 'wait').exists():
            time.sleep(12)
        if 'includedThreadIds' in req['params']:
            assert req['params']['includedThreadIds'] == ['demo29']
            result = dict(data=[header], nextCursor=None)
        elif req['params'].get('cursor') == 'page2':
            result = dict(data=[dict(header, id='second', name='Follow-up')])
        else:
            result = dict(data=[dict(header, id='other', cwd=str(home), name='Wrong directory'), header],
                          nextCursor='page2')
    elif method == 'thread/read':
        assert req['params']['threadId'] == 'demo29' and req['params']['includeTurns']
        turns = json.loads((home / 'turns').read_text())
        if (home / 'moved').exists():
            header['cwd'] = str(home)
        result = {'thread':dict(header, turns=turns)}
    else:
        raise AssertionError(method)
    print(json.dumps(dict(id=req['id'], result=result)), flush=True)
'''


def seed(home, real):
    project = home / 'summit'
    for path in ['runtime', 'config/temper', 'bin', 'codex', 'tmp', 'summit/src', 'summit/tests']:
        (home / path).mkdir(mode=0o700, parents=True, exist_ok=True)
    (project / 'src/weather.cpp').write_text(
        '// Test weather station\n\nstruct Reading {\n    int elevation;\n};\n\n'
        'bool in_range(Reading sample) {\n return sample.elevation < 9000;\n}\n')
    (project / 'tests/range.cpp').write_text('\n' * 11 + 'static_assert(1860 < 9000);\n')
    (home / '.bashrc').write_text('unset HISTFILE\nPS1="demo $ "\ntouch "$HOME/ready"\n')
    (home / 'config/temper/config.toml').write_text(
        'shell="/bin/bash"\nshow_welcome_on_startup=false\nworkspace_wallpaper=false\n'
        'wallpaper_animation=false\ncommand_history_enabled=false\neva_companion_enabled=false\n'
        'ai_enabled=false\nsidebar_visible=false\n[keybindings]\nbrowse_codex_files="F6"\n'
        'toggle_tab_privacy="F4"\n')
    if not real:
        fake = home / 'bin/codex'
        fake.write_text(SERVER)
        fake.chmod(0o700)
        changes = [dict(path='src/weather.cpp', kind=dict(type='update'),
                        diff='@@ -8 +8 @@\n- return sample.elevation < 7000;\n+ return sample.elevation < 9000;')]
        changes.append(dict(path='tests/range.cpp', kind=dict(type='add'),
                            diff='+static_assert(1860 < 9000);'))
        turns = [dict(id='t1', items=[
            dict(type='userMessage', id='one', content=[dict(type='text', text=QUESTION)]),
            dict(type='agentMessage', id='two', text=ANSWER),
            dict(type='reasoning', id='hidden', text='No display: src/private.cpp:99')]),
            dict(id='t2', items=[
                dict(type='userMessage', id='three', content=[dict(type='text', text='检查山地站的高度范围。')]),
                dict(type='fileChange', id='four', status='completed', changes=changes),
                dict(type='agentMessage', id='five', text='Altitude check in `src/weather.cpp:8:2`.\n\n'
                     '海拔上限调整为 9,000 米，边界测试已更新。\n'
                     'The comparison now excludes the upper bound. See `src/weather.cpp`.')])]
        (home / 'turns').write_text(json.dumps(turns))
        return
    stamp = '2026-12-29T10:05:00.000Z'
    folder = home / 'codex/sessions/2026/12/29'
    folder.mkdir(parents=True)
    data = []

    def event(kind, **payload):
        data.append(dict(timestamp=stamp, type=kind, payload=payload))

    event('session_meta', id=THREAD, timestamp=stamp, cwd=str(project), originator='codex_cli_rs',
          cli_version='0.172.0', source='cli', model_provider='openai', base_instructions={'text': 'Offline example'})
    event('event_msg', type='task_started', turn_id=TURN, started_at=1798538700)
    event('turn_context', turn_id=TURN, cwd=str(project), model='fixture', approval_policy='never',
          sandbox_policy={'type': 'read-only'}, summary='none',
          truncation_policy={'mode': 'tokens', 'limit': 12000})
    event('response_item', type='message', role='user', content=[{'type': 'input_text', 'text': QUESTION}])
    event('event_msg', type='user_message', message=QUESTION, images=[], local_images=[], text_elements=[])
    event('event_msg', type='agent_message', message=ANSWER)
    event('response_item', type='message', role='assistant', content=[{'type': 'output_text', 'text': ANSWER}])
    event('event_msg', type='task_complete', turn_id=TURN, last_agent_message=ANSWER)
    rollout = folder / f'rollout-2026-12-29T10-05-00-{THREAD}.jsonl'
    rollout.write_text(''.join(json.dumps(x) + '\n' for x in data))


def exercise(proc, home, reader, screenshots, real):
    def xdo(*args):
        return sp.check_output(['xdotool', *map(str, args)], text=True, timeout=12).strip()

    def wait(fn, reason):
        deadline = time.monotonic() + 13
        while time.monotonic() < deadline and proc.poll() is None:
            if value := fn():
                return value
            time.sleep(.12)
        raise AssertionError((reason, proc.poll()))

    def find(title):
        query = ['xdotool', 'search', '--onlyvisible', '--all', '--pid', str(proc.pid), '--name', title]
        return sp.run(query, stdout=sp.PIPE, text=True, timeout=10).stdout.splitlines()

    def focus(title):
        w = wait(lambda: find(title), title)[0]
        xdo('windowfocus', '--sync', w)
        time.sleep(.16)
        return w

    def shot(w, name):
        if screenshots:
            time.sleep(.25)
            sp.run(['import', '-window', w, screenshots / (name + '.png')], check=True, timeout=10)

    def key(chord):
        xdo('key', '--clearmodifiers', chord)
        time.sleep(.16)

    def click(w, x, y):
        xdo('mousemove', '--window', w, x, y, 'click', 1, 'mousemove', 1, 1)
        time.sleep(.24)

    def type_text(text):
        xdo('type', '--clearmodifiers', '--delay', 25, '--', text)
        time.sleep(.33)

    def copied(shortcut='ctrl+l'):
        reader.clipboard_clear()
        reader.clipboard_append('nothing')
        reader.update()
        key(shortcut)
        reader.update()
        return reader.clipboard_get(type='UTF8_STRING')

    title = '^Codex .*Project conversations$'
    wait((home / 'ready').is_file, 'Bash startup')
    time.sleep(.36)
    focus('Temper')
    if real:
        key('F6')
    else:
        key('ctrl+shift+p')
        focus('^Command palette$')
        type_text('Codex files')
        key('Return')
    win = focus(title)
    shot(win, '01-project')
    assert not (home / 'methods').exists()
    if not real:
        (home / 'wait').touch()
        key('Return')
        wait(lambda: (home / 'methods').exists() and 'thread/list' in
             (home / 'methods').read_text(), 'delayed session request')
        shot(win, '01b-cancel')
        click(win, 978, 615)
        (home / 'wait').unlink()
        key('F5')
    else:
        key('Return')
    time.sleep(1.5)
    shot(win, '02-sessions')
    click(win, 164, 217)
    time.sleep(1.1)
    shot(win, '03-references')
    def location(expected):
        def match():
            try:
                return copied() == expected
            except tk.TclError:
                return False
        wait(match, "location " + expected)

    def message(expected):
        click(win, 510, 309)
        key("ctrl+a")
        actual = copied('ctrl+c')
        assert expected in actual, (expected, actual)

    def filter_for(term):
        key("ctrl+f")
        type_text(term)
        key("Return")

    if not real:
        key('Down')
        location('tests/range.cpp')
        key('ctrl+f')
        type_text('cpp')
        key('Return')
        location('src/weather.cpp:8:2')
        print('PASS cancellation and keyboard selection', flush=True)
    filter_for('weather')
    location('src/weather.cpp:8:2')
    if not real:
        key('alt+Left')
        location('src/weather.cpp')
        message('return sample.elevation < 9000;')
        shot(win, '04-changes')
        key('alt+Left')
        location('src/weather.cpp:8:2')
        message(ANSWER)
    key('alt+Left')
    location('src/weather.cpp:7')
    key('ctrl+j')
    message(QUESTION)
    shot(win, '05-message')
    print('PASS file filter and older reference jumped to the exact original question', flush=True)
    key('alt+Right')
    message(ANSWER)
    key('ctrl+1')
    location('src/weather.cpp:7')
    if not real:
        key('ctrl+g')
        shot(win, '05a-change')
        message('return sample.elevation < 9000;')
        location('src/weather.cpp:7')
        assert '0/2 reviewed' in copied('ctrl+k')
        key('ctrl+shift+n')
        location('tests/range.cpp')
        marks = copied('ctrl+k')
        assert ('1/2 reviewed' in marks and '- [x] `src/weather.cpp`' in marks and
                '- [ ] `tests/range.cpp`' in marks and '9000' not in marks), marks
        shot(win, '05a-next')
        click(win, 247, 163)
        location('tests/range.cpp')
        shot(win, '05b-pending')
        key('ctrl+r')
        assert '2/2 reviewed' in copied('ctrl+k')
        shot(win, '05c-done')
        key('ctrl+1')
        key('ctrl+r')
        key('ctrl+1')
        filter_for('weather')
        location('src/weather.cpp:7')
        # Prepend and append messages so row numbers cannot serve as identities.
        payload = home / 'turns'
        turns = json.loads(payload.read_text())
        turns.insert(0, dict(id='earlier', items=[dict(type='agentMessage', id='one', text='src/weather.cpp:1')]))
        turns.append(dict(id='next', items=[dict(type='agentMessage', id='one', text='src/weather.cpp:9')]))
        payload.write_text(json.dumps(turns))
        key('F5')
        time.sleep(.55)
        location('src/weather.cpp:7')
        assert '- [x] `src/weather.cpp`' in copied('ctrl+k')
        shot(win, '06-pinned')
        for turn in turns:
            for item in turn['items']:
                if item['type'] == 'fileChange':
                    item['changes'][1]['diff'] = '+static_assert(2000 < 9000);'
        payload.write_text(json.dumps(turns))
        key('F5')
        time.sleep(.55)
        assert '0/2 reviewed' in copied('ctrl+k')
        location('src/weather.cpp:7')
        print('PASS review independent of references and reset on changed patch', flush=True)
        click(win, 585, 152)
        location('src/weather.cpp:9')
        key('alt+Left')
    else:
        key('alt+Right')
    location('src/weather.cpp:8:2')
    print('PASS distinct locations and pin across view changes', flush=True)
    key('ctrl+d')
    preview = focus('^Local source preview$')
    shot(preview, '07-before-read')
    click(preview, 713, 28)
    time.sleep(.65)
    shot(preview, '08-after-read')
    actual = copied('ctrl+c')
    assert actual == 'r', actual
    key('Escape')
    focus(title)
    if not real:
        (home / 'moved').touch()
        key('F5')
        time.sleep(.68)
        location('src/weather.cpp:8:2')
        shot(win, '09-project-changed')
        (home / 'summit').rename(home / 'archived')
        (home / 'summit').mkdir()
        before = (home / 'methods').read_text()
        key('F5')
        time.sleep(.52)
        location('src/weather.cpp:8:2')
        assert (home / 'methods').read_text() == before
        shot(win, '10-replaced')
        print('PASS project directory replaced, no further requests', flush=True)
        assert set((home / 'methods').read_text().splitlines()) == {
            'initialize', 'initialized', 'thread/list', 'thread/read'}
    key('Escape')
    wait(lambda: not find(title), 'browser closed')
    focus('Temper')
    key('F4')
    key('F6')
    assert not find(title), 'Codex opened in a private shell'
    print('PASS explicit preview, close and private-tab exclusion', flush=True)

def run(args):
    binary = args.binary.resolve(strict=True)
    screenshots = args.screenshots
    if screenshots:
        screenshots.mkdir(mode=0o700, parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="temper-codex-") as tmp:
        home = Path(tmp).resolve()
        seed(home, args.real)
        keep = ('DISPLAY', 'XAUTHORITY', 'PATH', 'LD_LIBRARY_PATH', 'XDG_DATA_DIRS')
        env = {k: os.environ[k] for k in keep if k in os.environ}
        env.update(PATH=str(home / 'bin') + ':' + env['PATH'], HOME=tmp, CODEX_HOME=str(home / 'codex'),
                   PWD=str(home / 'summit'), SHELL='/bin/bash', LC_ALL='C.UTF-8', TMPDIR=str(home / 'tmp'),
                   GTK_A11Y='none', G_DEBUG='fatal-criticals', GDK_BACKEND='x11', GSK_RENDERER='cairo',
                   GSETTINGS_BACKEND='memory', XDG_RUNTIME_DIR=str(home / 'runtime'),
                   XDG_CONFIG_HOME=str(home / 'config'), XDG_CACHE_HOME=str(home / 'cache'),
                   XDG_DATA_HOME=str(home / 'data'), XDG_STATE_HOME=str(home / 'state'))
        os.environ.clear()
        os.environ.update(env, MAGICK_THREAD_LIMIT='1')
        reader = tk.Tk()
        reader.withdraw()
        proc = sp.Popen([binary, '--mode', 'unified', '--no-restore'], env=env, cwd=home / 'summit')
        try:
            exercise(proc, home, reader, screenshots, args.real)
        finally:
            reader.destroy()
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=5)
                except sp.TimeoutExpired:
                    proc.kill()
                    proc.wait()


if __name__ == '__main__':
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('binary', type=Path)
    cli.add_argument('--screenshots', type=Path)
    cli.add_argument('--real', action='store_true')
    opts = cli.parse_args()
    if not __debug__ or 'xvfb-run.' not in os.environ.get('XAUTHORITY', ''):
        cli.error('Run under xvfb-run -a with a 1420x850 display and assertions enabled')
    if opts.real and not shutil.which('codex'):
        cli.error('Install Codex CLI with app-server support to test --real')
    run(opts)
