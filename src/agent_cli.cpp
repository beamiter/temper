#include "agent_cli.hpp"
#include <glib.h>
#include <sstream>
#include <stdexcept>
#include <unistd.h>

namespace temper {
using namespace std;

string find_cli_program(const string &name) {
    auto *path = g_getenv("PATH");
    if (!path || name.empty() || name.find('/') != string::npos || name.find('\0') != string::npos)
        return {};
    istringstream entries(path);
    for (string dir; getline(entries, dir, G_SEARCHPATH_SEPARATOR);) {
        if (!dir.starts_with('/'))
            continue;
        auto program = dir + (dir.ends_with('/') ? "" : "/") + name;
        if (!g_utf8_validate(program.c_str(), -1, nullptr))
            continue;
        bool valid = true;
        for (auto p = program.c_str(); *p; p = g_utf8_next_char(p)) {
            auto c = g_utf8_get_char(p);
            if (!g_unichar_isprint(c) || g_unichar_type(c) == G_UNICODE_FORMAT || c == 0x2028 ||
                c == 0x2029) {
                valid = false;
                break;
            }
        }
        if (valid && g_file_test(program.c_str(), G_FILE_TEST_IS_REGULAR) &&
            access(program.c_str(), X_OK) == 0)
            return program;
    }
    return {};
}

vector<string> agent_cli(const string &provider, bool resume) {
    if (provider != "codex" && provider != "agy")
        throw invalid_argument("Choose Codex or agy.");
    auto program = find_cli_program(provider);
    if (program.empty())
        throw runtime_error("Install " + provider + " or add its bin directory to the desktop PATH.");
    if (!resume)
        return {program};
    if (provider == "codex")
        return {program, "resume", "--last"};
    return {program, "--continue"};
}
} // namespace temper
