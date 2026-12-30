#!/usr/bin/env python3
"""Run python3 tests/eva_host.py [build/temper] with xvfb-run, xauth and xdotool."""

import json
import os
from pathlib import Path
import socket
import struct
import subprocess
import sys
import tempfile
import time


SESSION = "temper-test-session"
BOOT = "fixture-boot"
OUTPUT = "evaoutputprivate"
TYPED = "evainputprivate"


def xdo(*args):
    return subprocess.check_output(["xdotool", *args], text=True, timeout=15).strip()


class Coordinator:
    """A private protocol-1 fixture. Reject any unexpected terminal content."""

    def __init__(self, peer):
        self.peer = peer
        self.last = {}
        self.seq = 0
        self.host = None
        self.wait("hello")
        assert self.last["hello"]["host"] == dict(
            id=self.host, incarnation=1, surface_id="eva-overlay", retirement="native_presented"
        )
        self.send("accepted", session_id=SESSION, boot_id=BOOT, companion_id="eva")

    def send(self, kind, **fields):
        data = json.dumps(dict(type=kind, **fields)).encode()
        self.peer.sendall(struct.pack("!I", len(data)) + data)

    def read(self, size):
        data = bytearray()
        while len(data) < size:
            chunk = self.peer.recv(size - len(data))
            assert chunk, "host disconnected"
            data.extend(chunk)
        return data

    def receive(self):
        size = struct.unpack("!I", self.read(4))[0]
        assert 0 < size <= 65536
        raw = self.read(size)
        assert OUTPUT.encode() not in raw and TYPED.encode() not in raw
        msg = json.loads(raw)
        self.seq += 1
        if self.seq == 1:
            self.host = msg["source_id"]
            assert self.host.startswith("temper-")
        body = msg.pop("body")
        assert msg == dict(protocol_version=1, source_id=self.host, source_seq=self.seq,
                           event_id=f"{self.host}-1-{self.seq}", session_id=SESSION,
                           boot_id=BOOT if self.seq > 1 else "")
        kind = body["type"]
        if kind == "geometry":
            assert set(body) == {"type", "revision", "viewport", "candidates", "exclusions"}
            assert body["revision"] > self.last.get(kind, {}).get("revision", 0)
            view = body["viewport"]
            for rect in [view, *body["candidates"], *body["exclusions"]]:
                assert set(rect) == {"x", "y", "width", "height"}
                assert rect["width"] > 0 and rect["height"] > 0
            for rect in body["candidates"]:
                for pos, span in [("x", "width"), ("y", "height")]:
                    assert view[pos] <= rect[pos] <= view[pos] + view[span] - rect[span]
                for blocked in body["exclusions"]:
                    assert any(rect[p] + rect[s] <= blocked[p] or blocked[p] + blocked[s] <= rect[p]
                               for p, s in [("x", "width"), ("y", "height")])
        elif kind == "input":
            assert set(body) == {"type", "active", "selecting"}
            assert type(body["active"]) is bool and type(body["selecting"]) is bool
        elif kind == "focus":
            assert set(body) == {"type", "focused"} and type(body["focused"]) is bool
        elif kind == "hello":
            assert self.seq == 1 and set(body) == {"type", "host"}
        elif kind == "prepared":
            assert set(body) == {"type", "epoch"} and type(body["epoch"]) is int
        else:
            assert body == {"type": "withdraw"}
        self.last[kind] = body

    def wait(self, kind, **fields):
        deadline = time.monotonic() + 10
        while True:
            body = self.last.get(kind)
            if body and fields.items() <= body.items() and (kind != "geometry" or body["candidates"]):
                return
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise AssertionError(f"missing {kind} {fields}, last messages: {self.last}")
            self.peer.settimeout(remaining)
            try:
                self.receive()
            except TimeoutError as exc:
                raise AssertionError(f"missing {kind} {fields}, last messages: {self.last}") from exc


def metadata(server, proc, window, home):
    xdo("type", "--delay", "15", "--", f"echo {TYPED} > proof")
    xdo("key", "Return")
    server.wait("input", active=True, selecting=False)
    assert not server.last["geometry"]["candidates"]
    server.wait("input", active=False, selecting=False)
    server.wait("geometry")
    assert (home / "proof").read_text().strip() == TYPED
    # Drag across actual VTE output, then clear that selection with a click.
    xdo("mousemove", "--window", window, "45", "215", "mousedown", "1",
        "mousemove", "--window", window, "390", "265")
    server.wait("input", selecting=True)
    xdo("mouseup", "1")
    # A protocol round trip distinguishes persistent selection from dragging.
    time.sleep(.15)
    server.send("prepare", epoch=1)
    server.wait("prepared", epoch=1)
    assert server.last["input"]["selecting"]
    assert not server.last["geometry"]["candidates"]
    xdo("click", "1")
    server.wait("input", selecting=False)
    server.wait("geometry")
    xdo("key", "ctrl+shift+w")
    server.wait("withdraw")
    time.sleep(.2)
    assert proc.poll() is None, "window closed before withdrawal acknowledgement"
    server.send("withdrawal_accepted", host_id=server.host, incarnation=1)
    assert proc.wait(timeout=5) == 0


def pixels(rect):
    # Xvfb's memory-mapped XWD contains a network-order header and colour map.
    # Sample the candidate with room for the title bar and window borders.
    data = Path("Xvfb_screen0").read_bytes()
    header = struct.unpack_from("!25I", data)
    start = header[0] + 12 * header[19]
    stride = header[12]
    x, y = int(rect["x"]), int(rect["y"])
    start += 4 * x
    width = 4 * (int(rect["width"]) + 32)
    rows = range(y, y + int(rect["height"]) + 128)
    crop = b"".join(data[start + stride*r:start + stride*r + width] for r in rows)
    return memoryview(crop).cast("I")


def overlay(server, proc, _window, _home):
    token = dict(host_id=server.host, incarnation=1, surface_id="eva-overlay",
                 companion_id="eva", boot_id=BOOT, epoch=1)
    rect = server.last["geometry"]["candidates"][0]
    area = rect["width"] * rect["height"]
    base = pixels(rect)

    def changed_pixels():
        return sum(a != b for a, b in zip(base, pixels(rect)))

    server.send("snapshot", revision=1, mode="follow_me", pose="idle", token=token,
                recovery_blocked=False)
    server.send("prepare", epoch=1)
    server.wait("prepared", epoch=1)
    time.sleep(.25)
    assert changed_pixels() < area * .02, "snapshot alone displayed Eva"
    server.send("grant", revision=1, token=token)
    for visible in (True, False):
        if not visible:
            server.send("revoke", token=token)
        for _ in range(40):
            time.sleep(.075)
            delta = changed_pixels()
            if (visible and delta > area / 2) or (not visible and delta < area * .02):
                break
        else:
            raise AssertionError(f"expected visible={visible}, changed pixels={delta}")
        assert proc.poll() is None
    # Xvfb need not supply native presentation timings. Never manufacture
    # retirement evidence from this readback or acknowledge an unproven clear.


def run(binary, scenario):
    with tempfile.TemporaryDirectory(dir=".") as path, socket.socket(socket.AF_UNIX) as listener:
        home = Path(path).resolve()
        endpoint = home / "eva.sock"
        listener.bind(str(endpoint))
        endpoint.chmod(0o600)
        listener.listen(1)
        listener.settimeout(15)
        settings = home / "config/temper/config.toml"
        settings.parent.mkdir(parents=True)
        settings.write_text("show_welcome_on_startup = false\nsidebar_visible = false\n"
                            "workspace_wallpaper = false\nwallpaper_animation = false\n"
                            "eva_companion_enabled = true\n")
        (home / ".bashrc").write_text(
            f"printf '%s\\n' {OUTPUT * 4}{{1..14}}\nPS1='test $ '\nprintf '\\033[?25l'\n: > ready\n")
        env = dict(os.environ, HOME=str(home), XDG_RUNTIME_DIR=str(home),
                   XDG_CONFIG_HOME=str(home / "config"), XDG_STATE_HOME=str(home / "state"),
                   XDG_DATA_HOME=str(home / "data"), XDG_CACHE_HOME=str(home / "cache"),
                   XDG_SESSION_ID=SESSION, EVA_COMPANION_SOCKET=str(endpoint),
                   GTK_A11Y="none", G_DEBUG="fatal-criticals", GDK_BACKEND="x11",
                   GDK_SCALE="1", GSK_RENDERER="cairo")
        proc = subprocess.Popen([binary, "--no-restore", "--mode", "shell"], cwd=home, env=env)
        try:
            window = xdo("search", "--all", "--onlyvisible", "--sync",
                         "--pid", str(proc.pid), "--name", "Temper").splitlines()[0]
            xdo("windowfocus", "--sync", window, "mousemove", "1", "1")
            for _ in range(60):
                if (home / "ready").exists():
                    break
                time.sleep(.05)
            else:
                raise AssertionError("test shell failed to start")
            # Let VTE lay out the test text before the first geometry report.
            time.sleep(.2)
            with listener.accept()[0] as peer:
                server = Coordinator(peer)
                server.wait("focus", focused=True)
                server.wait("input", active=False, selecting=False)
                server.wait("geometry")
                scenario(server, proc, window, home)
        finally:
            if proc.poll() is None:
                proc.terminate()
                proc.wait(timeout=5)


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--in-xvfb":
        assert Path("Xvfb_screen0").is_file()
        run(sys.argv[2], metadata)
        run(sys.argv[2], overlay)
        print("Shared Eva geometry, input privacy, withdrawal and grant/revoke pixels passed")
    else:
        binary = Path(sys.argv[1] if len(sys.argv) > 1 else "build/temper").resolve()
        keep = {"PATH", "LD_LIBRARY_PATH", "XDG_DATA_DIRS", "LANG", "TMPDIR"}
        with tempfile.TemporaryDirectory(prefix="temper-eva-") as directory:
            subprocess.run(["xvfb-run", "-a", "-s", "-screen 0 1280x900x24 -fbdir .",
                            sys.executable, Path(__file__).resolve(), "--in-xvfb", binary],
                           cwd=directory, env={k: v for k, v in os.environ.items() if k in keep},
                           check=True)
