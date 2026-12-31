#include "codex.hpp"
#include <cassert>
#include <cerrno>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <glib.h>
#include <stdexcept>
#include <sys/wait.h>
#include <thread>

namespace fs = std::filesystem;
using namespace std;
using temper::codex::request;

namespace {
void script(const fs::path &path, const string &text) {
    ofstream(path) << text;
    fs::permissions(path, fs::perms::owner_all);
}

const char fake[] = R"PY(#!/usr/bin/python3 -I
import json, os, signal, sys, time
from pathlib import Path

home = Path.home()
mode = (home / "mode").read_text()
assert sys.argv[1:] == ["app-server", "--listen", "stdio://"]
assert os.getcwd() == os.environ["PWD"] == "/"
assert os.environ["PATH"] == str(home / "tools")
assert os.environ["CODEX_HOME"] == str(home / "profile")
assert "OPENAI_API_KEY" not in os.environ
assert os.getpid() == os.getpgrp()
assert not sys.stdin.isatty()
if mode == "closed":
    sys.exit(0)

def read():
    return json.loads(sys.stdin.readline())

def send(value):
    print(json.dumps(value), flush=True)

init = read()
assert init["method"] == "initialize" and init["id"] == 1
assert init["params"]["capabilities"] == {"explicitGatewayOauth": True}
assert init["params"]["clientInfo"]["name"] == "temper"
send({"method":"account/updated","params":{}})
if mode == "init-error":
    send({"id":1,"error":{"code":-1,"message":"private mock content"}})
    assert not sys.stdin.readline()
    (home / "clean").touch()
    sys.exit(0)

send({"id":1,"result":{"userAgent":"mock","codexHome":str(home / "profile")}})
assert read() == {"method":"initialized"}
query = read()
assert query["id"] == 2 and query["method"] == "thread/list"
cursor = 'a"b\\c中文' if mode == "page" else None
project = str(home / '项目 "one"')
params = dict(cwd=project, limit=40, archived=False, currentAccountOnly=True,
              useStateDbOnly=True, sortKey="updated_at", cursor=cursor)
if mode.startswith("read"):
    params["includedThreadIds"] = ["thread_9-id"]
assert query["params"] == params
(home / "asked").touch()
send({"method":"thread/status/changed","params":{"id":2}})
if mode.startswith("read"):
    entry = dict(cwd=project, id="thread_9-id", source="cli")
    rows = {"read-denied": [], "read-wrong-id": [dict(entry, id="other")],
            "read-moved": [dict(entry, cwd=str(home))], "read-ephemeral": [dict(entry, ephemeral=True)],
            "read-duplicate": [entry,entry]}.get(mode, [entry])
    send({"id":2, "result":dict(data=rows, nextCursor="more" if mode == "read-page" else None)})
    if mode != "read":
        assert not sys.stdin.readline()  # No thread/read after a failed visibility check.
        (home / "clean").touch()
        sys.exit(0)
    query = read()
    assert query == dict(id=3, method="thread/read", params=dict(threadId="thread_9-id", includeTurns=True))
if mode == "read":
    blob = "甲" * 10000
    data = json.dumps({"id":3,"result":{"thread":{"id":"thread_9-id","text":blob}}}, ensure_ascii=False).encode()
    for i in range(0, len(data), 373):
        os.write(1, data[i:i+373])
    os.write(1, b"\n")
elif mode in ("page", "empty"):
    send({"id":2,"result":{"data":[],"nextCursor":None}})
elif mode == "wrong": send({"id":3,"result":{}})
elif mode == "string": send({"id":"2","result":{}})
elif mode == "float": send({"id":2.0,"result":{}})
elif mode == "duplicate": print('{"id":1,"id":2,"result":{}}',flush=True)
elif mode == "server": send({"id":2,"method":"item/commandExecution/requestApproval","params":{}})
elif mode == "error": send({"id":2,"error":{"code":-1,"message":"private mock content"}})
elif mode == "bad": print('{"id":2,"result":',flush=True)
elif mode == "nul": send({"id":2,"result":{"text":"before\0after"}})
elif mode == "deep": send({"id":2,"result":{"text":json.loads("["*80+"]"*80)}})
elif mode == "big":
    for _ in range(257):
        sys.stdout.buffer.write(b"x"*65536)
elif mode == "stall":
    signal.signal(signal.SIGTERM, signal.SIG_IGN)
    (home / "blocked").touch()
    time.sleep(30)
else: raise AssertionError(mode)
# The client must close stdin without authorizing, resuming or sending a turn.
assert not sys.stdin.readline()
(home / "clean").touch()
)PY";

void reaped() {
    assert(waitpid(-1, nullptr, WNOHANG) == -1 && errno == ECHILD);
}
} // namespace

int main() {
    g_autofree char *tmp = g_dir_make_tmp("temper-codex-server-XXXXXX", nullptr);
    assert(tmp);
    fs::path home = tmp, old = fs::current_path(), tools = home / "tools", project = home / "项目 \"one\"";
    fs::create_directories(tools);
    fs::create_directories(home / "profile");
    fs::create_directories(project / "bin");
    script(project / "codex", "#!/bin/sh\n: > \"$HOME/untrusted\"\nexit 1\n");
    script(tools / "stub", fake);
    fs::create_symlink("stub", tools / "codex");
    fs::current_path(project);
    g_setenv("HOME", tmp, true);
    g_setenv("CODEX_HOME", (home / "profile").c_str(), true);
    g_setenv("OPENAI_API_KEY", "fake-unused", true);
    // Never search the actual user's PATH in any branch of this test.
    g_setenv("PATH", ":.:bin", true);
    atomic_bool cancelled = false;
    auto reject = [&](string path, string thread = {}, string cursor = {}) -> string {
        try {
            request(path, thread, cursor, cancelled);
            assert(false);
        } catch (const runtime_error &e) {
            string reason = e.what();
            assert(!reason.empty() && reason.find("private mock") == string::npos);
            reaped();
            return reason;
        }
        return {};
    };
    reject(project);
    g_setenv("PATH", project.c_str(), true);
    reject(project);
    fs::create_symlink(project, home / "alias");
    g_setenv("PATH", (home / "alias").c_str(), true);
    reject(project);
    fs::create_symlink(tools, project / "redirect");
    g_setenv("PATH", (project / "redirect").c_str(), true);
    assert(reject(project).find("outside") != string::npos);
    assert(!fs::exists(home / "untrusted"));

    string search = ".:bin:" + (project / "bin").string() + ":" + tools.string();
    g_setenv("PATH", search.c_str(), true);
    auto choose = [&](const char *mode) {
        ofstream(home / "mode") << mode;
        fs::remove(home / "asked");
        fs::remove(home / "clean");
    };
    choose("empty");
    reject(".");
    reject(project / "bin/..");
    reject(project, "../bad");
    reject(project, "valid", "cursor");
    reject(project, {}, "bad\ntext");
    reject(project, {}, "line\u2028break");
    reject(project, {}, string(4097, 'x'));
    cancelled = true;
    assert(reject(project).find("cancel") != string::npos);
    cancelled = false;
    assert(!fs::exists(home / "asked"));
    for (auto mode : {"empty", "page", "read"}) {
        choose(mode);
        string what = mode;
        auto result = request(project, what == "read" ? "thread_9-id" : "",
                              what == "page" ? "a\"b\\c中文" : "", cancelled);
        if (what == "read") {
            string text;
            for (int i = 0; i < 10000; ++i)
                text += "甲";
            assert(result == R"({"thread":{"id":"thread_9-id","text":")" + text + R"("}})");
        } else
            assert(result == R"({"data":[],"nextCursor":null})");
        assert(fs::exists(home / "clean"));
        reaped();
    }
    for (auto mode :
         {"read-denied", "read-wrong-id", "read-moved", "read-ephemeral", "read-duplicate", "read-page"}) {
        choose(mode);
        assert(reject(project, "thread_9-id").find("confirm") != string::npos);
        assert(fs::exists(home / "asked") && fs::exists(home / "clean"));
    }

    for (auto mode : {"closed", "init-error", "wrong", "string", "float", "duplicate", "server", "error",
                      "bad", "nul", "deep", "big"}) {
        choose(mode);
        string reason = reject(project);
        if (string(mode) == "closed")
            continue;
        if (string(mode) == "init-error")
            assert(!fs::exists(home / "asked") && fs::exists(home / "clean"));
        else
            assert(fs::exists(home / "asked"));
        if (string(mode) == "big")
            assert(reason.find("16 MiB") != string::npos);
        if (string(mode) == "server")
            assert(fs::exists(home / "clean"));
    }
    choose("stall");
    jthread stop([&] {
        for (int i = 0; i < 500 && !fs::exists(home / "blocked"); ++i)
            this_thread::sleep_for(10ms);
        cancelled = true;
    });
    assert(reject(project).find("cancel") != string::npos);
    stop.join();
    assert(fs::exists(home / "blocked"));
    if (g_getenv("TEMPER_TEST_CODEX_TIMEOUT")) {
        cancelled = false;
        assert(reject(project).find("timed out") != string::npos);
    }
    fs::current_path(old);
    fs::remove_all(home);
}
