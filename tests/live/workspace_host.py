"""Private synthetic v2 Workspace host for the live GTK tests."""
from copy import deepcopy
import json
import os
from pathlib import Path
import select
import socket
import tempfile
import threading

TASK = '683ea297-ead2-42b9-9925-fb25f5488e0f'
RUN = 'e611c393-20da-4cd4-9fee-0b32c1642ef1'


def _conversation(task):
    return 'jterm:task:v1:' + json.dumps(['anvil', 'demo', task], separators=(',', ':'))


def _runtime(state, tmp):
    raw = os.fsencode(state)
    if len(raw) < 70:
        return state / 'run'
    a, b, mask = 0xcbf29ce484222325, 0x84222325cbf29ce4, (1 << 64) - 1
    for byte in raw:
        a = (a ^ byte) * 0x100000001b3 & mask
        b ^= byte
        b = ((b << 7) | (b >> 57)) * 0x9e3779b185ebca87 & mask
    return tmp / f'jterm-session-{os.geteuid()}-{a:016x}{b:016x}'


class WorkspaceHost:
    """Use as a context manager. Merge host.env into the temporary app environment."""

    def __init__(self, home, project='summit', task_id=TASK, extra=False):
        home = Path(home).resolve()
        assert project and project not in ('.', '..') and Path(project).name == project
        (home / project).mkdir(mode=0o700, exist_ok=True)
        self.project, self.task_id, self.run_id = project, task_id, RUN
        self.cwd, self.conversation = str(home / project), _conversation(task_id)
        self.requests, self.calls = [], []
        self.changed = self.paused = False
        self.cancelled = threading.Event()
        self._done = threading.Event()
        self._error = None
        self._worker = threading.Thread(target=self._serve, daemon=True)
        self._state = Path(tempfile.mkdtemp(prefix='agent-', dir=home))
        tmp = self._state / 'tmp'
        tmp.mkdir(mode=0o700)
        self.env = dict(JTERM_WORKSPACE_STATE_DIR=str(self._state), TMPDIR=str(tmp))
        self._run = _runtime(self._state, tmp)
        self._run.mkdir(mode=0o700)
        (self._run / 'leases').mkdir(mode=0o700)

        def repo(path, task, run):
            link = dict(conversation=_conversation(task), task_id=task, run_id=run, source_sequence=19)
            return dict(path=str(path), tasks=[link], identity=dict(full_name=f'demo/{Path(path).name}'))

        repos = [repo(self.cwd, task_id, RUN)]
        if extra:
            repos.insert(0, repo(home / 'formatter', 'ca787c67-c177-44d7-8869-336634df9f97',
                                 '82c247e6-c741-457e-bde3-c17c8667e478'))
        self.mission = dict(id=project, revision=7, repositories=repos, title="Weather station",
                            goal="Review the altitude limit.", required_environment="local")
        self.catalog = [dict(id="inventory", revision=1, repositories=[], title="库存复核",
                             goal="Check remaining stock.", required_environment="local"),
                        deepcopy(self.mission)]
        self.native = dict(id=self.conversation, incarnation=RUN, sequence=20, ownership_locked=False,
                           task=dict(id=task_id, repo_root=self.cwd, status='ready_for_review'))
        self.native['namespace'] = 'demo'
        source = dict(conversation=self.conversation, event_id='turn:1', revision='rev1')
        self.context = dict(conversation=self.conversation, revision=3,
                            goal='Check the altitude ceiling.', completed='Updated the weather station.',
                            remaining='Review the boundary test.', constraints='Local fixtures only.',
                            materials=[
                                dict(id='change', kind='Diff', label='Altitude limit', text='-7000\n+9000',
                                     truncated=False, source=None),
                                dict(id='run', kind='Log', label='验证记录', text='9000 m\tPASS',
                                     truncated=True, source=source)])

    def __enter__(self):
        self._listener = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        base = os.open(self._run, os.O_DIRECTORY | os.O_RDONLY)
        try:
            self._listener.bind(f'/proc/self/fd/{base}/host.sock')
        finally:
            os.close(base)
        (self._run / 'host.sock').chmod(0o600)
        self._listener.settimeout(.1)
        self._listener.listen()
        self._worker.start()
        return self

    def __exit__(self, *_):
        self._done.set()
        self._worker.join(4)
        self._listener.close()
        assert not self._worker.is_alive()
        if self._error:
            raise self._error

    def _reply(self, request):
        if request == {"Command": dict(version=2, command="MissionList")}:
            self.requests.append(request)
            self.calls.append('MissionList')
            return {'Missions': dict(missions=self.catalog)}
        command, = request['Command']['command']
        assert command in ('ReadMission', 'InspectNative', 'ReadContext', 'ReadReviewedContext')
        params = dict(id=self.project if command == 'ReadMission' else self.conversation)
        if command == 'ReadReviewedContext':
            params.update(expected_revision=self.context['revision'], expected_mission=self.project,
                          expected_mission_revision=self.mission['revision'], expected_cwd=self.cwd,
                          expected_incarnation=self.run_id)
        assert request == {'Command': dict(version=2, command={command: params})}, request
        self.requests.append(request)
        self.calls.append(command)
        if command == 'ReadMission':
            return {'Mission': dict(mission=self.mission, report=None)}
        if command == 'InspectNative':
            return {'Native': dict(snapshot=self.native, control=None)}
        packet = deepcopy(self.context)
        if self.changed:
            packet['materials'][0]['text'] = '-7000\n+8000'
        return {'Context': dict(context=packet)}

    def _serve(self):
        try:
            while not self._done.is_set():
                try:
                    client, _ = self._listener.accept()
                except TimeoutError:
                    continue
                with client, client.makefile('rb') as data:
                    client.settimeout(3)
                    line = data.readline(65536)
                    assert line.endswith(b'\n')
                    reply = self._reply(json.loads(line))
                    while self.paused and not self._done.is_set():
                        if select.select([client], [], [], .04)[0]:
                            assert not client.recv(1)
                            self.cancelled.set()
                            break
                    else:
                        if not self._done.is_set():
                            client.sendall(json.dumps({'Reply': {'Ok': reply}}, ensure_ascii=False).encode() + b'\n')
        except Exception as error:
            self._error = error
