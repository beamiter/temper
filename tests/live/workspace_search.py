#!/usr/bin/env python3
"""Exercise Workspace history against a synthetic, private v2 host.
xvfb-run -a python3 -B tests/live/workspace_search.py build/temper [--screenshots DIR]
Requires Bash, python3-tk and xdotool. PNGs also require ImageMagick.
"""
import argparse
import json
import os
from pathlib import Path
import subprocess as sp
import tempfile
import time
import tkinter as tk

from workspace_host import WorkspaceHost
from workspace_materials import PALETTE, key, type_text, xdo

TITLE = '^Workspace history$'
QUERY = 'body:"inventory"'
EMPTY = 'unchanged clipboard'
MESSAGE = 'Inventory report\n\nTwelve items checked.\nTwo items pending.'
PARTIAL = 'Inventory review\n\n库存复核：12 件已核对，2 件待确认。\nOnly the indexed portion is available.'


class HistoryHost(WorkspaceHost):
    """Reject implicit reads, changes to the query, and all other methods."""

    def __init__(self, home):
        super().__init__(home, project='inventory')
        self.expected = []
        row = dict(id='jterm:api:11111111-1111-4111-8111-111111111111', kind='Api',
                   title='Stock\rcount', provider='API', cwd='', preview='⚠️ 复核', updated_at_ms=1710774000000,
                   archived=False, pinned=False, tags=['⚠️'], runtime='Idle')
        self.api = dict(row=row, source='ApiMessage', snippet='Inventory report…', truncated=False,
                        anchor=dict(event_id='message:11', message_sequence=11, revision='message-v1:11'))
        task = dict(row, id=self.conversation, kind='Task', title='Inventory reconciliation',
                    provider='Local', cwd=self.cwd, tags=['release'])
        self.task = dict(row=task, source='ImportedHistory', snippet='Inventory review…', truncated=True,
                         anchor=dict(event_id='external:reviewed-material', message_sequence=None,
                                     revision='source-v1'))
        self.archived = dict(self.task, row=dict(task, archived=True))
        self.updated = dict(self.archived, anchor=dict(self.task['anchor'], revision='source-v2'))

    def page(self, hits, before=None, more=None, scoped=False, archived=False, query=QUERY):
        request = dict(query=query, before=before, limit=30, include_archived=archived,
                       conversation=self.conversation if scoped else None)
        coverage = dict(conversations=12, indexed_documents=147, pending_conversations=1,
                        pending_messages=4, external_documents=8, provider_history_complete=False)
        return {'Search': dict(request=request)}, {'Search': dict(page=dict(
            hits=hits, next_before=more, coverage=coverage))}

    def document(self, hit, **changes):
        anchor = hit['anchor']
        request = dict(conversation=hit['row']['id'], event_id=anchor['event_id'], revision=anchor['revision'])
        doc = dict(request, source=hit['source'], message_sequence=anchor['message_sequence'],
                   truncated=hit['truncated'], text=MESSAGE if hit == self.api else PARTIAL)
        doc.update(changes)
        return {'ReadSearchDocument': request}, {'SearchDocument': dict(document=doc)}

    def _reply(self, request):
        assert len(self.calls) < len(self.expected), ('Unexpected Workspace command', request)
        command, response = self.expected[len(self.calls)]
        expected = {'Command': dict(version=2, command=command)}
        # Compare wire types as well (in Python False == 0).
        assert json.dumps(request, sort_keys=True) == json.dumps(expected, sort_keys=True), (request, expected)
        self.calls.append(next(iter(command)))
        return response


def exercise(proc, host, home, reader, shots, safe):
    def wait(check, label):
        end = time.monotonic() + 7
        while proc.poll() is None and time.monotonic() < end:
            if host._error:
                raise host._error
            if result := check():
                return result
            time.sleep(.04)
        raise AssertionError((label, proc.poll(), host.calls))

    def find(title):
        args = ['xdotool', 'search', '--onlyvisible', '--all', '--pid', str(proc.pid), '--name', title]
        for _ in range(5):
            result = sp.run(args, text=True, capture_output=True, timeout=10)
            if not result.returncode:
                return result.stdout.splitlines()
            if result.returncode == 1 and not result.stderr.strip():
                return []
            if 'BadWindow' not in result.stderr:
                raise AssertionError((title, result.stderr))
            time.sleep(.04)
        raise AssertionError(title)

    def focus(title):
        win = wait(lambda: find(title), title)[0]
        xdo('windowfocus', '--sync', win)
        time.sleep(.23)
        return win

    def shot(name):
        if shots:
            xdo('mousemove', 1, 1)
            time.sleep(.2)
            sp.run(['import', '-window', win, shots / f'{name}.png'], check=True, timeout=12)

    def send(chord, pair):
        host.expected.append(pair)
        key(chord)
        wait(lambda: len(host.calls) == len(host.expected), chord)
        time.sleep(.19)

    def body(expected=EMPTY):
        reader.clipboard_clear()
        reader.clipboard_append(EMPTY)
        reader.update()
        key('ctrl+d')
        key('ctrl+a')
        key('ctrl+c')
        reader.update()
        actual = reader.clipboard_get(type='UTF8_STRING')
        assert actual == expected, (actual, expected)

    def cancel(chord, pair, stop):
        host.paused = True
        host.cancelled.clear()
        send(chord, pair)
        key(stop)
        wait(host.cancelled.is_set, 'outstanding socket closed')
        host.paused = False

    def filters():
        # The existing query is scoped to an exact conversation and includes archives.
        project = '/tmp/Stock "review"'
        base = QUERY + r' provider:"Local" project:"/tmp/Stock \"review\""'
        filtered = base + ' is:pinned kind:task'
        hit = dict(host.updated, row=dict(host.updated['row'], cwd=project, pinned=True))

        def page(hits, query=filtered, **kwargs):
            return host.page(hits, scoped=True, archived=True, query=query, **kwargs)

        key('ctrl+shift+f')
        type_text('Local')
        key('Tab')
        type_text(project)
        send('Return', page([hit], query=base))
        key('Tab')
        key('space')
        key('End')  # All → Task
        key('Return')
        for _ in range(3):  # Needs attention, Running, Pinned
            key('Tab')
        key('space')
        send('F5', page([], more=44))
        send('ctrl+n', page([hit], before=44))
        shot('08-filtered')
        key('ctrl+shift+f')
        cancel('ctrl+o', host.document(hit), 'x')
        body()
        key('ctrl+shift+r')
        send('Return', page([host.updated], query=QUERY))
        print('PASS quoted project, provider, kind and pinned filters, paging, edit cancellation and reset',
              flush=True)

    main = focus('Temper')
    if not safe:
        wait((home / 'ready').is_file, 'Bash startup')
    key('ctrl+shift+p')
    palette = focus(PALETTE)
    type_text('Workspace history')
    key('Return')
    if safe:
        assert palette in find(PALETTE) and not find(TITLE)
        key('Escape')
        print('PASS safe mode excludes Workspace history', flush=True)
        return

    win = focus(TITLE)
    key('Return')  # Blank and unsubmitted queries must never start a request.
    type_text(QUERY)
    time.sleep(.27)
    assert not host.calls
    send('Return', host.page([], more=120))
    shot('01-empty-page')
    send('ctrl+n', host.page([host.api], before=120, more=91))
    send('ctrl+n', host.page([host.api, host.task], before=91, more=55))
    shot('02-results')
    send('ctrl+o', host.document(host.api))
    body(MESSAGE)
    print('PASS cursor through empty page, explicit read, first selection preserved', flush=True)

    key('ctrl+f')
    key('Down')
    # Moving to the next hit must discard an in-flight read. A retained page
    # duplicate would also make the next request read the API message again.
    cancel('ctrl+o', host.document(host.api), 'Down')
    body()
    send('ctrl+o', host.document(host.task))
    send('ctrl+n', host.page([], before=55))
    key('ctrl+n')  # Null cursor must stop pagination.
    shot('03-truncated')
    body(PARTIAL)
    key('ctrl+shift+k')
    body()
    send('ctrl+o', host.document(host.task))
    body(PARTIAL)
    print('PASS loading more preserves open evidence, Clear text keeps results', flush=True)
    key('ctrl+l')
    body()
    send('F5', host.page([host.task], scoped=True))
    key('ctrl+i')
    send('Return', host.page([host.archived], scoped=True, archived=True))
    shot('04-scoped-archived')
    send('ctrl+o', host.document(host.archived, revision='source-v2'))
    shot('05-stale-revision')
    body()
    print('PASS deduplication, opaque conversation scope, archive opt-in and revision mismatch', flush=True)

    filters()
    key('ctrl+l')
    refresh = host.page([host.updated], archived=True)
    send('F5', refresh)
    send('ctrl+o', host.document(host.updated, truncated=False))
    body()
    send('F5', refresh)
    send('ctrl+o', host.document(host.updated))
    body(PARTIAL)
    key('ctrl+f')
    type_text('review')
    body()
    print('PASS truncation mismatch, exact updated text, editing clears selection', flush=True)

    review = host.page([host.updated], archived=True, query='review')
    cancel('F5', review, 'ctrl+period')
    shot('06-cancelled')
    send('F5', review)
    cancel('ctrl+o', host.document(host.updated), 'ctrl+period')
    body()
    send('F5', review)
    send('ctrl+o', host.document(host.updated))
    body(PARTIAL)
    cancel('F5', review, 'Escape')
    wait(lambda: not find(TITLE), 'history closed')
    print('PASS search and read cancellation, retry and close disconnect', flush=True)

    xdo('windowfocus', '--sync', main)
    key('F6')
    win = focus(TITLE)
    type_text(QUERY)
    send('Return', host.page([host.api]))
    key('Down')
    send('Return', host.document(host.api))
    shot('07-api-message')
    body(MESSAGE)
    # Close with a live selection. Signal handlers must not access retired controls.
    key('Escape')
    wait(lambda: not find(TITLE), 'history closed')
    xdo('windowfocus', '--sync', main)
    key('F4')
    wait(lambda: xdo('getwindowname', main).startswith('Private '), 'private tab')
    key('F6')
    assert not find(TITLE)
    print('PASS configured action, Enter on a result, close loaded text and private-tab guard', flush=True)


def run(args):
    binary = args.binary.resolve(strict=True)
    if args.screenshots:
        args.screenshots.mkdir(mode=0o700, parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='temper-history-') as tmp:
        home = Path(tmp).resolve()
        for path in ('runtime', 'config/temper', 'cache', 'data', 'state'):
            (home / path).mkdir(mode=0o700, parents=True)
        (home / '.bashrc').write_text('unset HISTFILE\nPS1="demo $ "\ntouch "$HOME/ready"\n')
        (home / 'config/temper/config.toml').write_text(
            'shell="/bin/bash"\nshow_welcome_on_startup=false\nworkspace_wallpaper=false\n'
            'wallpaper_animation=false\ncommand_history_enabled=false\neva_companion_enabled=false\n'
            'ai_enabled=false\nsidebar_visible=false\n[keybindings]\nsearch_workspace_history="F6"\n'
            'toggle_tab_privacy="F4"\n')
        with HistoryHost(home) as host:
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
    run(args)
