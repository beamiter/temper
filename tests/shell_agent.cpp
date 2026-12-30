#include "shell_agent.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <glib.h>

using namespace std;
using namespace temper::agent;

int main() {
    auto action = parse(R"({"action":"run","command":"printf '你好'"})");
    assert(action && action->command == "printf '你好'" && action->message.empty());
    auto done = parse(R"({"action":"done","message":"Finished"})");
    assert(done && done->command.empty() && done->message == "Finished");
    for (auto text :
         {"echo hello", R"([{"action":"run","command":"pwd"}])",
          R"({"action":"run","command":"pwd","execute":true})",
          R"({"action":"run","command":"pwd","command":"ls"})",
          R"({"action":"run","action":"run","command":"ls"})", R"({"action":"run","command":"pwd\nls"})",
          R"({"action":"run","command":"pwd\u0000ls"})", R"({"action":"run","command":42})",
          R"({"action":"run","command":"pwd"} {"action":"done","message":"ok"})",
          R"({"action":"done","command":"ls"})", R"({"action":"run","command":"   "})",
          R"({"action":"run","command":"a\u202eb"})", R"({"action":"run","command":"a\u001bb"})",
          R"({"action":"run","command":"a\tb"})", R"({"action":"run","command":"a\rb"})"})
        assert(!parse(text));
    assert(!valid_command(string("a\0b", 3)));
    assert(!valid_command(string(4097, 'a')));
    assert(warning("pwd") != warning("sudo true"));
    assert(warning("pwd") != warning("echo hi | cat"));

    Proposal proposal;
    assert(!proposal.review());
    proposal.offer("pwd");
    auto first = *proposal.review();
    proposal.edit("ls");
    proposal.edit("pwd");
    assert(!proposal.consume(first, true));
    auto current = *proposal.review();
    assert(!proposal.consume(current, false));
    proposal.reject();
    assert(!proposal.consume(current, true));
    proposal.offer("pwd");
    assert(!proposal.consume(current, true));
    proposal.edit("ls\npwd");
    assert(!proposal.review());
    proposal.edit("./mock");
    auto approved = *proposal.review();
    assert(proposal.consume(approved, true));
    assert(!proposal.consume(approved, true));

    namespace fs = std::filesystem;
    auto *raw = g_dir_make_tmp("temper-proposal-XXXXXX", nullptr);
    assert(raw);
    fs::path folder(raw);
    g_free(raw);
    ofstream(folder / "mock") << "#!/bin/sh\nprintf 'mock output'\nprintf ' and error' >&2\nexit 7\n";
    fs::permissions(folder / "mock", fs::perms::owner_all);
    Execution local;
    bool finished = false;
    local.start(folder.string(), approved.command, [&](string status, string output) {
        assert(status == "Exit 7");
        assert(output == "mock output and error");
        finished = true;
    });
    auto wait = [&] {
        auto deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
        while (!finished && g_get_monotonic_time() < deadline) {
            g_main_context_iteration(nullptr, false);
            g_usleep(10000);
        }
        assert(finished && !local.running());
        finished = false;
    };
    wait();
    ofstream(folder / "mock") << "#!/bin/sh\nprintf '%70000s' 'x'\n";
    local.start(folder.string(), "./mock", [&](string status, string output) {
        assert(status == "Exit 0 · output truncated" && output.size() == 65536);
        finished = true;
    });
    wait();
    ofstream(folder / "mock") << "#!/bin/sh\nwhile :; do :; done\n";
    local.start(folder.string(), "./mock", [&](string status, string) {
        assert(status == "Stopped");
        finished = true;
    });
    local.stop();
    wait();
    fs::remove_all(folder);
}
