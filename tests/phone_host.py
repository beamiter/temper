#!/usr/bin/env python3
"""Run python3 tests/phone_host.py [build/temper] with xvfb-run, xauth and xdotool.

The private fixture uses one new profile and a shell with test text only. The
mock broker never submits a command and has no network listener.
"""

import json
import os
from pathlib import Path
import re
import select
import socket
import struct
import subprocess
import sys
import tempfile
import time


PROMPT = "temper-share-test"
TYPED = "localtestword"


def xdo(*args):
    return subprocess.check_output(["xdotool", *args], text=True, timeout=15).strip()


def key(name):
    xdo("key", "--clearmodifiers", name)
    time.sleep(.2)


def focus(pid, title):
    window = xdo("search", "--all", "--onlyvisible", "--sync", "--pid", str(pid),
                 "--name", title).splitlines()[0]
    xdo("windowfocus", "--sync", window)
    time.sleep(.15)
    return window


def request(peer, op, **fields):
    def read(size):
        data = bytearray()
        while len(data) < size:
            chunk = peer.recv(size - len(data))
            assert chunk, "unexpected disconnect"
            data.extend(chunk)
        return data

    payload = json.dumps(dict(op=op, **fields)).encode()
    peer.sendall(struct.pack("!I", len(payload)) + payload)
    size = struct.unpack("!I", read(4))[0]
    assert 0 < size <= 512 * 1024
    return json.loads(read(size))


def frame_text(frame):
    return "\n".join("".join(text for text, _, _, _ in row) for row in frame["rows"])


def check_share(peer, pid, writable, previous, history):
    peer.settimeout(5)
    catalog = request(peer, "list")
    assert catalog["status"] == "catalog"
    (pane,) = catalog["panes"]
    uid = pane["id"]
    assert re.fullmatch("[0-9a-f]{32}", uid) and uid != previous
    assert pane == dict(id=uid, pid=pid, number=1, label="Temper", app="temper", writable=writable)
    if previous:
        assert request(peer, "read", pane=previous) == {"status": "gone"}

    reply = request(peer, "read", pane=uid)
    assert reply["status"] == "frame", reply["status"]
    frame = reply["frame"]
    assert frame["writable"] is writable
    assert 1 <= frame["cols"] <= 512 and 1 <= len(frame["rows"]) <= 160
    assert frame["history"] == (48 if history else 0)
    assert frame["history"] < len(frame["rows"])
    live = frame["rows"][frame["history"]:]
    if history:
        assert "test-row-" in frame_text(dict(rows=frame["rows"][:48]))
    assert len(live) > 1 and PROMPT in frame_text(dict(rows=live))
    assert "test-row-001" not in frame_text(frame)
    assert PROMPT in frame_text(frame)
    assert re.fullmatch("[0-9a-f]{16}", frame["revision"])
    assert request(peer, "read", pane=uid, known=frame["revision"]) == {"status": "unchanged"}

    # Input remains on the prompt. No Enter or other key is sent by the peer.
    word = dict(kind="text", text=TYPED, submit=False)
    generation = frame["generation"]
    if writable:
        assert request(peer, "write", pane=uid, generation=generation ^ 1, input=word) == {"status": "gone"}
    reply = request(peer, "write", pane=uid, generation=generation, input=word)
    assert reply == {"status": "accepted" if writable else "read_only"}, reply
    for _ in range(30):
        time.sleep(.08)
        text = frame_text(request(peer, "read", pane=uid)["frame"])
        if text.count(TYPED) == int(writable):
            break
    else:
        raise AssertionError("unexpected input on the shared pane")
    return uid


def consent(proc, listener):
    def disconnected():
        assert not select.select([listener], [], [], .25)[0], "connection without user consent"

    def dialog():
        key("ctrl+alt+p")
        focus(proc.pid, "^Share this pane")
        disconnected()

    window = focus(proc.pid, "Temper")
    disconnected()
    dialog()
    key("Return")  # Cancel has initial focus.
    disconnected()
    xdo("windowfocus", "--sync", window)
    previous = None
    for writable, history in ((False, False), (False, True), (True, False)):
        dialog()
        if history:
            key("alt+h")
            disconnected()
        if writable:
            key("alt+i")
            disconnected()
        key("alt+s")
        xdo("windowfocus", "--sync", window)
        with listener.accept()[0] as peer:
            previous = check_share(peer, proc.pid, writable, previous, history)
            key("ctrl+alt+p")
            assert peer.recv(1) == b"", "stop did not disconnect the local broker"
        disconnected()
    key("ctrl+shift+w")
    assert proc.wait(timeout=5) == 0


def card_history(proc, listener):
    window = focus(proc.pid, "Temper")
    time.sleep(.35)

    def command(text):
        xdo("type", "--delay", "5", "--", text)
        key("Return")
        time.sleep(.45)

    def share():
        key("ctrl+alt+p")
        focus(proc.pid, "^Share this pane")
        key("alt+h")
        key("alt+s")
        xdo("windowfocus", "--sync", window)
        peer = listener.accept()[0]
        peer.settimeout(5)
        pane = request(peer, "list")["panes"][0]
        assert not pane["writable"]
        assert request(peer, "read", pane=pane["id"])["frame"]["history"] == 0
        return peer, pane["id"]

    command("echo before-connection")
    peer, uid = share()
    with peer:
        command("echo after-connection; seq 1 43")
        for _ in range(30):
            frame = request(peer, "read", pane=uid)["frame"]
            if frame["history"]:
                break
            time.sleep(.1)
        assert 1 <= frame["history"] <= 48
        past = frame_text(dict(rows=frame["rows"][:frame["history"]]))
        assert "after-connection" in past and "before-connection" not in past and "echo " not in past
        key("ctrl+alt+z")
        hidden = request(peer, "read", pane=uid, known=frame["revision"])["frame"]
        assert not hidden["history"] and "after-connection" not in frame_text(hidden)
        key("ctrl+alt+x")
        shown = request(peer, "read", pane=uid, known=hidden["revision"])["frame"]
        assert shown["history"] > 0 and "after-connection" in frame_text(shown)
        key("alt+shift+f")
        xdo("type", "--delay", "10", "--", "not-a-match")
        time.sleep(.35)
        assert not request(peer, "read", pane=uid)["frame"]["history"]
        key("Escape")
        key("alt+shift+f")
        key("ctrl+a")
        key("BackSpace")
        time.sleep(.35)
        assert not request(peer, "read", pane=uid)["frame"]["history"]
        key("Escape")
        assert request(peer, "read", pane=uid)["frame"]["history"]
        key("alt+shift+o")
        key("ctrl+alt+c")
        key("ctrl+alt+u")
        assert request(peer, "read", pane=uid)["frame"]["history"] == 0
        key("ctrl+alt+p")
        assert peer.recv(1) == b""
    peer, _ = share()
    peer.close()
    assert not select.select([listener], [], [], 2.5)[0], "unexpected reconnection after broker close"
    key("ctrl+shift+w")
    assert proc.wait(timeout=5) == 0


def run(binary):
    with tempfile.TemporaryDirectory() as path, socket.socket(socket.AF_UNIX) as listener:
        home = Path(path).resolve()
        endpoint = home / "jterm-remote-v1/temper.sock"
        endpoint.parent.mkdir(mode=0o700)
        listener.bind(str(endpoint))
        endpoint.chmod(0o600)
        listener.listen(1)
        listener.settimeout(8)
        settings = home / "config/temper/config.toml"
        settings.parent.mkdir(parents=True)
        settings.write_text("show_welcome_on_startup = false\nwallpaper_animation = false\n"
                            "eva_companion_enabled = false\n[keybindings]\n"
                            'collapse_all_blocks = "Ctrl+Alt+Z"\n'
                            'expand_all_blocks = "Ctrl+Alt+X"\n'
                            'clear_blocks = "Ctrl+Alt+C"\n'
                            'undo_clear_blocks = "Ctrl+Alt+U"\n'
                            'phone_share = "Ctrl+Alt+P"\n')
        (home / ".bashrc").write_text("PS1='test $ '\nprintf 'test-row-%03d\\n' {1..100}\n" +
                                      f"printf '%s\\n' {PROMPT}\n")
        env = dict(os.environ, HOME=str(home), XDG_RUNTIME_DIR=str(home), JTERM_REMOTE="on",
                   XDG_CONFIG_HOME=str(home / "config"), XDG_STATE_HOME=str(home / "state"),
                   XDG_DATA_HOME=str(home / "data"), XDG_CACHE_HOME=str(home / "cache"),
                   GTK_A11Y="none", G_DEBUG="fatal-criticals", GDK_BACKEND="x11",
                   GSK_RENDERER="cairo")
        for mode, check in (("shell", consent), ("block", card_history)):
            proc = subprocess.Popen([binary, "--no-restore", "--mode", mode], env=env, cwd=home)
            try:
                check(proc, listener)
            finally:
                if proc.poll() is None:
                    proc.terminate()
                    proc.wait(timeout=5)
    print("Phone consent, bounded scrollback, new cards, read-only access, bound input and stop passed")


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--in-xvfb":
        run(sys.argv[2])
    else:
        binary = Path(sys.argv[1] if len(sys.argv) > 1 else "build/temper").resolve()
        keep = {"PATH", "LD_LIBRARY_PATH", "XDG_DATA_DIRS", "LANG", "TMPDIR"}
        subprocess.run(["xvfb-run", "-a", sys.executable, Path(__file__).resolve(),
                        "--in-xvfb", binary], check=True,
                       env={k: v for k, v in os.environ.items() if k in keep})
