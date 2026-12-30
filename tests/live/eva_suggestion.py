#!/usr/bin/env python3
"""Run the binding client only with jcompaniond's debug fixture transport."""
import json
import os
from pathlib import Path
import stat
import subprocess
import sys
import tempfile
import time


def configure(profile):
    profile.mkdir(mode=0o700)
    settings = dict(enabled=True, provider="openai_responses",
                    endpoint="https://api.openai.com/v1/responses", model="gpt-6.1-sol",
                    structured_outputs=True, max_output_tokens=1024, timeout_ms=5000,
                    max_requests_per_session=8, decision="v2", reasoning_effort="low",
                    daily_budget_usd=0.5)
    decision = dict(mode="offer_help", utterance="Would you like to review the failed build?",
                    gesture=None, attention_ref="task:build", evidence_refs=["evt:task:build:3:failed"],
                    proposal=dict(kind="offer_agent_task", target_ref="task:build",
                                  summary="检查本地构建的失败原因并建议修复"),
                    memory_candidates=[], explanation="The fixture reported a failed build.")
    content = dict(type="output_text", text=json.dumps(decision, ensure_ascii=False))
    response = dict(id="fixture-suggestion", object="response", status="completed", error=None,
                    incomplete_details=None,
                    output=[dict(type="message", role="assistant", status="completed", content=[content])],
                    usage=dict(input_tokens=1800, output_tokens=400, total_tokens=2200))
    for name, data in (("provider.json", settings),
                       ("provider-fixture-responses.json", [dict(status=200, body=response)])):
        path = profile / name
        path.write_text(json.dumps(data), encoding="utf-8")
        path.chmod(0o600)


def exercise(daemon, client, root):
    profile, endpoint = root / "profile", root / "eva.sock"
    configure(profile)
    env = dict(HOME=str(root), XDG_SESSION_ID="temper-fixture", XDG_RUNTIME_DIR=str(root),
               XDG_CONFIG_HOME=str(root / "config"), XDG_DATA_HOME=str(root / "data"),
               XDG_STATE_HOME=str(root / "state"), XDG_CACHE_HOME=str(root / "cache"),
               EVA_COMPANION_SOCKET=str(endpoint), JTERM_WORKSPACE_STATE_DIR=str(root / "workspace"),
               TMPDIR=str(root), PATH=str(root / "no-tools"), LANG="C.UTF-8",
               LD_LIBRARY_PATH=os.environ.get("LD_LIBRARY_PATH", ""))
    with tempfile.TemporaryFile(dir=root) as log:
        server = subprocess.Popen([daemon, profile], cwd=root, stdin=subprocess.DEVNULL,
                                  env=dict(env, EVA_COMPANION_FIXTURE_TRANSPORT="1"),
                                  stdout=subprocess.DEVNULL, stderr=log)
        try:
            banner = b"EVA provider uses the SIMULATED fixture transport (debug build only)"
            for _ in range(150):
                if server.poll() is not None:
                    raise RuntimeError("The isolated coordinator exited before admission.")
                if (endpoint.is_socket() and stat.S_IMODE(endpoint.stat().st_mode) == 0o600
                        and banner in os.pread(log.fileno(), 65536, 0)):
                    break
                time.sleep(.05)
            else:
                raise RuntimeError("A debug coordinator with simulated transport is required.")
            subprocess.run([client, "--isolated-suggestion"], cwd=root, env=env,
                           timeout=35, stdin=subprocess.DEVNULL, check=True)
        finally:
            server.terminate()
            try:
                server.wait(timeout=4)
            except subprocess.TimeoutExpired:
                server.kill()
                server.wait()


if __name__ == "__main__":
    if len(sys.argv) != 2 or not sys.argv[1]:
        sys.exit("Supply JCOMPANIOND=/path/to/debug/jcompaniond")
    with tempfile.TemporaryDirectory(prefix="temper-suggestion-") as temp:
        exercise(Path(sys.argv[1]).resolve(strict=True), Path("build/eva-live").resolve(strict=True),
                 Path(temp).resolve())
