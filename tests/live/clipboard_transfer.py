#!/usr/bin/env python3
"""xvfb-run -a python3 -B tests/live/clipboard_transfer.py build/test-clipboard_text"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile
import time
import tkinter as tk


def transfer(owner, binary, mode, text):
    owner.clipboard_clear()
    owner.clipboard_append(text)
    owner.update()
    proc = subprocess.Popen([binary, mode])
    deadline = time.monotonic() + 12
    try:
        while proc.poll() is None:
            if time.monotonic() >= deadline:
                raise TimeoutError(mode)
            # For cancellation, leave the selection request unanswered.
            if mode != "--stalled":
                owner.update()
            time.sleep(.001)
        if proc.returncode:
            raise subprocess.CalledProcessError(proc.returncode, proc.args)
        print("PASS", mode, flush=True)
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    args = parser.parse_args()
    if "xvfb-run." not in os.environ.get("XAUTHORITY", ""):
        parser.error("Run under xvfb-run -a to isolate the clipboard")
    binary = args.binary.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="temper-clipboard-") as home:
        os.environ.update(HOME=home, XDG_CACHE_HOME=home + "/cache", XDG_CONFIG_HOME=home + "/config",
                          XDG_RUNTIME_DIR=home, XDG_DATA_HOME=home + "/data", XDG_STATE_HOME=home + "/state",
                          GSK_RENDERER="cairo", GDK_BACKEND="x11", GTK_A11Y="none",
                          GSETTINGS_BACKEND="memory", G_DEBUG="fatal-warnings", LC_ALL="C.UTF-8")
        owner = tk.Tk()
        owner.withdraw()
        try:
            # A three-byte character crosses the first 16 KiB read boundary.
            prefix = "a" * 16383 + "文"
            exact = prefix + "b" * (1024 * 1024 - len(prefix.encode()))
            transfer(owner, binary, "--external", exact)
            transfer(owner, binary, "--oversize", exact + "x")
            transfer(owner, binary, "--stalled", "pending")
        finally:
            owner.destroy()


if __name__ == "__main__":
    main()
