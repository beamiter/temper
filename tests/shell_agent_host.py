#!/usr/bin/env python3
"""Opt-in local integration test. Run python3 tests/shell_agent_host.py [build/temper].

Requires Xvfb, xvfb-run, xauth, xdotool and Bash. Only the temporary loopback
fixture sees the two user questions. No account or provider is required.
"""

from http.server import BaseHTTPRequestHandler
import json
import os
from pathlib import Path
import socketserver
import subprocess
import sys
import tempfile
import threading
import time


COMMAND = "printf approved > agent-proof && printf localoutputonly"
QUESTIONS = ("firstfixturequestion", "secondfixturequestion")


class Provider(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        size = int(self.headers.get("Content-Length", 0))
        if not 0 < size < 65536:
            self.send_error(400)
            return
        request = json.loads(self.rfile.read(size))
        self.server.requests.append((self.path, bool(self.headers.get("Authorization")), request))
        if len(self.server.requests) == 1:
            reply = dict(action="run", command=COMMAND)
        else:
            reply = dict(action="done", message="Fixture complete")
        body = json.dumps(dict(choices=[dict(message=dict(content=json.dumps(reply)))])).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def xdo(*args):
    return subprocess.check_output(["xdotool", *map(str, args)], timeout=15, text=True).strip()


def key(*keys):
    xdo("key", "--clearmodifiers", "--delay", 70, *keys)
    time.sleep(.1)


def wait_for(test, description, proc):
    deadline = time.monotonic() + 12
    while not test():
        if proc.poll() is not None:
            raise AssertionError(f"Temper exited while waiting for {description}")
        if time.monotonic() > deadline:
            raise AssertionError(f"Timed out waiting for {description}")
        time.sleep(.05)


def focus(proc, title):
    window = xdo("search", "--sync", "--all", "--onlyvisible", "--pid", proc.pid,
                 "--name", title).splitlines()[0]
    xdo("windowfocus", "--sync", window)
    time.sleep(.2)
    return window


def click(window, x, bottom):
    # Window-relative offsets for the dialog's bottom rows at 1x, independent
    # of the X server's placement of transient windows.
    geometry = dict(line.split("=", 1) for line in
                    xdo("getwindowgeometry", "--shell", window).splitlines())
    if x < 0:
        x += int(geometry["WIDTH"])
    xdo("mousemove", "--window", window, x, int(geometry["HEIGHT"]) - bottom, "click", 1)


def send_question(panel, server, proc, index):
    click(panel, 90, 110)
    key("ctrl+a")
    xdo("type", "--delay", 18, "--", QUESTIONS[index])
    click(panel, -55, 40)
    wait_for(lambda: len(server.requests) > index, "explicit Send", proc)
    time.sleep(.5)
    assert len(server.requests) == index + 1, "unexpected automatic request"
    path, authorized, body = server.requests[index]
    assert path == "/v1/chat/completions" and not authorized
    assert body == dict(model="temper-fixture", max_tokens=1024,
                        messages=[dict(role="user", content=QUESTIONS[index])]), body


def exercise(binary, home, server):
    config = home / "config/temper/config.toml"
    config.parent.mkdir(parents=True)
    config.write_text(
        'shell = "/bin/bash"\n'
        'show_welcome_on_startup = false\nworkspace_wallpaper = false\n'
        'wallpaper_animation = false\neva_companion_enabled = false\n'
        'ai_enabled = true\nai_provider = "ollama"\nai_model = "temper-fixture"\n'
        f'ai_base_url = "http://127.0.0.1:{server.server_address[1]}"\n')
    (home / ".bashrc").write_text("PS1='test $ '\nprintf 'terminalonly\\n'\n: > shell-ready\n")
    proof = home / "agent-proof"
    env = dict(os.environ, HOME=str(home), XDG_RUNTIME_DIR=str(home),
               XDG_CONFIG_HOME=str(home / "config"), XDG_STATE_HOME=str(home / "state"),
               XDG_CACHE_HOME=str(home / "cache"), XDG_DATA_HOME=str(home / "data"),
               GTK_A11Y="none", GDK_SCALE="1", GTK_THEME="Adwaita", GDK_BACKEND="x11",
               GSK_RENDERER="cairo", G_DEBUG="fatal-criticals", NO_PROXY="*")
    proc = subprocess.Popen([binary, "--mode", "block", "--no-restore", "-c", config],
                            cwd=home, env=env)
    try:
        main = focus(proc, "Temper")
        wait_for((home / "shell-ready").exists, "temporary shell", proc)
        time.sleep(.4)
        key("ctrl+alt+g")
        panel = focus(proc, "Shell Agent")
        assert not server.requests and not proof.exists()
        send_question(panel, server, proc, 0)
        assert not proof.exists(), "proposal ran on receipt"

        click(panel, 246, 40)  # Approve & Run
        focus(proc, "Run one local command")
        assert not proof.exists(), "first click bypassed the final approval"
        key("Escape")
        focus(proc, "Shell Agent")
        assert not proof.exists(), "cancelling ran the proposal"

        click(panel, 246, 40)
        focus(proc, "Run one local command")
        assert not proof.exists()
        key("Tab", "space")  # Cancel has initial focus. The next button is Run once.
        wait_for(lambda: proof.exists() and proof.read_text() == "approved", "execution", proc)
        time.sleep(.5)
        assert len(server.requests) == 1, "command output was sent automatically"
        focus(proc, "Shell Agent")
        send_question(panel, server, proc, 1)
        key("Escape")
        xdo("windowfocus", "--sync", main)
        key("ctrl+shift+w")
        assert proc.wait(timeout=10) == 0
        assert len(server.requests) == 2
    finally:
        if proc.poll() is None:
            proc.terminate()
            proc.wait(timeout=5)


def main(binary):
    assert Path("Xvfb_screen0").is_file(), "a private Xvfb is required"
    with tempfile.TemporaryDirectory(dir=".") as path, socketserver.TCPServer(
            ("127.0.0.1", 0), Provider) as server:
        server.requests = []
        worker = threading.Thread(target=server.serve_forever, daemon=True)
        worker.start()
        try:
            exercise(binary, Path(path).resolve(), server)
        finally:
            server.shutdown()
            worker.join()
    print("Shell Agent shortcut, private request, cancel, one-time approval and output privacy passed")


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--in-xvfb":
        main(sys.argv[2])
    else:
        target = Path(sys.argv[1] if len(sys.argv) > 1 else "build/temper").resolve(strict=True)
        keep = {"PATH", "LD_LIBRARY_PATH", "XDG_DATA_DIRS", "LANG", "TMPDIR"}
        with tempfile.TemporaryDirectory(prefix="temper-agent-") as directory:
            subprocess.run(["xvfb-run", "-a", "-s", "-screen 0 1280x900x24 -fbdir .",
                            sys.executable, Path(__file__).resolve(), "--in-xvfb", target],
                           cwd=directory, env={k: v for k, v in os.environ.items() if k in keep},
                           check=True)
