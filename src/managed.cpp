#include "managed.hpp"
#include <algorithm>
#include <charconv>
#include <filesystem>
#include <glib.h>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <termios.h>
#include <unistd.h>

namespace temper {
namespace {
using namespace std;
using Args = vector<string>;
constexpr auto usage = "Use --manage [--title TITLE] [--] COMMAND [ARG...], "
                       "--jterm-live-sessions --table or --jterm-reattach --pick [--filter TEXT]";

string take(gchar *s) {
    string out = s ? s : "";
    g_free(s);
    return out;
}

Args client() {
    auto tmux = take(g_find_program_in_path("tmux"));
    if (tmux.empty())
        throw runtime_error("Managed CLI sessions require tmux");
    return {tmux, "-L", "temper-" + to_string(getuid()), "-f", "/dev/null"};
}

// Session names have a strict alphabet. The generated ID keeps reattachment
// stable across renames, pid reuse or a change in the session list ordering.
// Never derive labels from command arguments, pane output or the terminal title.
string encode(string_view label) {
    if (label.empty() || label.size() > 160 || !g_utf8_validate(label.data(), label.size(), nullptr))
        throw invalid_argument("Expected a UTF-8 label of 1–160 bytes");
    for (auto p = label.data(); p < label.data() + label.size(); p = g_utf8_next_char(p)) {
        auto c = g_utf8_get_char(p);
        if (!g_unichar_isprint(c) || g_unichar_type(c) == G_UNICODE_FORMAT || c == 0x2028 || c == 0x2029)
            throw invalid_argument("Invalid label character");
    }
    string text;
    constexpr char hex[] = "0123456789abcdef";
    for (unsigned char c : label) {
        text += hex[c >> 4];
        text += hex[c & 15];
    }
    return text;
}
string decode(string_view text) {
    if (text.empty() || text.size() > 320 || text.size() % 2)
        return {};
    string result;
    for (size_t i = 0; i < text.size(); i += 2) {
        int hi = g_ascii_xdigit_value(text[i]), lo = g_ascii_xdigit_value(text[i + 1]);
        if (hi < 0 || lo < 0)
            return {};
        result.push_back(char(hi * 16 + lo));
    }
    try {
        if (encode(result) == text)
            return result;
    } catch (const invalid_argument &) {
    }
    return {};
}

struct Session {
    string name, id, provider, title;
    bool attached;
};

string casefold(const string &s) {
    return take(g_utf8_casefold(s.c_str(), -1));
}

vector<Session> sessions(const string &filter, bool detached) {
    auto args = client();
    args.insert(args.end(), {"list-sessions", "-F", "#{session_name} #{session_attached}"});
    vector<char *> pointers;
    for (auto &arg : args)
        pointers.push_back(arg.data());
    pointers.push_back(nullptr);
    gchar *output = nullptr, *error = nullptr;
    int status = 0;
    if (!g_spawn_sync(nullptr, pointers.data(), nullptr, G_SPAWN_DEFAULT, nullptr, nullptr, &output, &error,
                      &status, nullptr))
        throw runtime_error("Cannot start tmux");
    istringstream lines(take(output));
    auto message = take(error);
    if (status && message.find("no server running") == string::npos &&
        message.find("No such file or directory") == string::npos &&
        message.find("no sessions") == string::npos)
        throw runtime_error("Cannot list local Temper tmux sessions");
    istringstream query(casefold(filter));
    Args words;
    for (string word; query >> word;)
        words.push_back(word);
    vector<Session> out;
    for (string line; getline(lines, line);) {
        istringstream fields(line);
        string name, extra;
        unsigned count;
        if (!(fields >> name >> count) || fields >> extra || !name.starts_with("temper-") ||
            name.size() < 49 || name[43] != '-' || (detached && count))
            continue;
        auto id = name.substr(7, 36);
        if (!g_uuid_string_is_valid(id.c_str()))
            continue;
        size_t middle = name.find('-', 44);
        if (middle == string::npos)
            continue;
        auto provider = decode(name.substr(44, middle - 44));
        auto title = decode(name.substr(middle + 1));
        if (provider.empty() || title.empty())
            continue;
        auto search = casefold(provider + " " + title + " " + id);
        if (ranges::all_of(words, [&](auto &word) { return search.find(word) != string::npos; }))
            out.push_back({name, id, provider, title, count != 0});
    }
    return out;
}

size_t select_session(size_t count) {
    cout << "Choose a detached session (q or Esc to cancel): " << flush;
    string value;
    termios prior{};
    if (tcgetattr(STDIN_FILENO, &prior) == 0) {
        auto input = prior;
        input.c_lflag &= ~(ICANON | ECHO | ISIG);
        input.c_cc[VMIN] = 1;
        input.c_cc[VTIME] = 0;
        if (tcsetattr(STDIN_FILENO, TCSANOW, &input) != 0)
            throw runtime_error("Cannot read session choice");
        struct Restore {
            termios saved;
            ~Restore() { tcsetattr(STDIN_FILENO, TCSANOW, &saved); }
        } restore{prior};
        for (char c;;) {
            if (!cin.get(c) || c == 'q' || c == 'Q' || c == 27 || c == 3 || c == 4) {
                cout << '\n';
                return 0;
            }
            if (c == '\n' || c == '\r')
                break;
            if (c == 127 || c == '\b') {
                if (!value.empty()) {
                    value.pop_back();
                    cout << "\b \b" << flush;
                }
            } else if (g_ascii_isdigit(c) && value.size() < 8) {
                value += c;
                cout << c << flush;
            }
        }
        cout << '\n';
    } else if (!getline(cin, value) || value == "q" || value == "Q" || value == "\033")
        return 0;
    size_t index = 0;
    auto [ptr, ec] = from_chars(value.data(), value.data() + value.size(), index);
    if (ec != errc{} || ptr != value.data() + value.size() || !index || index > count)
        throw invalid_argument("Invalid session number");
    return index;
}

int launch_session(char **argv, Args args, Launch &launch) {
    if (parse_cli(1, argv, launch) != -1)
        return 1;
    launch.mode = "shell";
    launch.restore = launch.session = false;
    launch.command = {"/usr/bin/env", "-u", "TMUX", "-u", "TMUX_PANE"};
    launch.command.insert(launch.command.end(), args.begin(), args.end());
    return -1;
}
} // namespace

std::optional<int> managed_cli(int argc, char **argv, Launch &launch) try {
    if (argc < 2)
        return nullopt;
    string_view action = argv[1];
    if (action == "--manage") {
        int first = 2;
        string title;
        if (first < argc && string_view(argv[first]) == "--title") {
            if (++first == argc)
                throw invalid_argument(usage);
            title = argv[first++];
        }
        if (first < argc && string_view(argv[first]) == "--")
            ++first;
        if (first == argc || !*argv[first])
            throw invalid_argument(usage);
        if (string_view(argv[first]).find('=') != string_view::npos ||
            string_view(argv[first]).starts_with('-'))
            throw invalid_argument("Expected an executable name");
        string program = filesystem::path(argv[first]).filename().string();
        if (title.empty())
            title = program;
        auto name = "temper-" + take(g_uuid_string_random()) + "-" + encode(program) + "-" + encode(title);
        auto args = client();
        // Multiple arguments make tmux exec the program directly. Protect a
        // final semicolon from tmux's own command-separator parser.
        args.insert(args.end(), {"new-session", "-s", name, "--", "/usr/bin/env", "--"});
        for (int i = first; i < argc; ++i) {
            string value = argv[i];
            if (value.ends_with(';'))
                value.insert(value.size() - 1, 1, '\\');
            args.push_back(value);
        }
        args.insert(args.end(), {";", "bind-key", "-n", "C-]", "detach-client"});
        return launch_session(argv, move(args), launch);
    }
    bool pick = action == "--jterm-reattach";
    if (!pick && action != "--jterm-live-sessions")
        return nullopt;
    bool mode = false;
    string filter;
    for (int i = 2; i < argc; ++i) {
        string_view option = argv[i];
        if (!mode && option == (pick ? "--pick" : "--table"))
            mode = true;
        else if (option == "--filter" && ++i < argc && filter.empty())
            filter = argv[i];
        else
            throw invalid_argument(usage);
    }
    if ((pick && !mode) || filter.size() > 4096 || !g_utf8_validate(filter.c_str(), -1, nullptr))
        throw invalid_argument(usage);
    auto matches = sessions(filter, pick);
    if (matches.empty()) {
        cout << "No matching local Temper sessions.\n";
        return 0;
    }
    cout << "#\tState\tProvider\tTitle\tRun ID\n";
    size_t number = 0;
    for (auto &s : matches)
        cout << ++number << '\t' << (s.attached ? "Live" : "Detached") << '\t' << s.provider << '\t'
             << s.title << '\t' << s.id << '\n';
    if (!pick)
        return 0;
    auto index = select_session(matches.size());
    if (!index)
        return 0;
    auto &selected = matches[index - 1];
    auto args = client();
    // Resolve the exact generated name at attachment time. Never detach an
    // existing viewer, even if the choice became stale while awaiting input.
    args.insert(args.end(),
                {"if-shell", "-F", "-t", "=" + selected.name + ":", "#{==:#{session_attached},0}",
                 "attach-session -t =" + selected.name, "display-message -p 'Session no longer available'"});
    return launch_session(argv, move(args), launch);
} catch (const std::invalid_argument &e) {
    std::cerr << "temper: " << e.what() << '\n';
    return 2;
} catch (const std::exception &e) {
    std::cerr << "temper: " << e.what() << '\n';
    return 1;
}
} // namespace temper
