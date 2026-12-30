#include "terminal.hpp"
#include <chrono>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
#include <unistd.h>

using namespace temper;
using namespace std::chrono_literals;
static bool until(const std::function<bool()> &fn) {
    auto start = std::chrono::steady_clock::now();
    while (!fn() && std::chrono::steady_clock::now() - start < 4s) {
        while (g_main_context_iteration(nullptr, false)) {
        }
        std::this_thread::sleep_for(8ms);
    }
    return fn();
}
int main() {
    if (!gtk_init_check()) {
        std::cout << "No display; run xvfb-run -a make check for PTY tests\n";
        return 0;
    }
    auto t = std::make_shared<Terminal>();
    auto *window = GTK_WINDOW(gtk_window_new());
    gtk_window_set_default_size(window, 830, 450);
    gtk_window_set_child(window, t->widget());
    gtk_window_present(window);
    std::vector<Block> blocks;
    t->completed = [&](Block b, long row) {
        std::cout << "row " << row << " [" << b.command << "] " << b.status << " output [" << b.output
                  << "]\n";
        blocks.push_back(b);
    };
    auto temp = g_dir_make_tmp("temper-pty-XXXXXX", nullptr);
    g_setenv("HOME", temp, true);
    std::ofstream(std::string(temp) + "/.bashrc") << R"(PS1="READY> "; HISTCONTROL=ignorespace)" << std::endl;
    t->spawn("/", {"/bin/bash"}, true);
    auto send = [&](const char *line) {
        t->note_input();
        vte_terminal_feed_child(t->vte, line, -1);
    };
    if (!until([&] { return t->alive() && t->text().find("READY>") != std::string::npos; })) {
        std::cerr << "No prompt: " << t->text() << "\n";
        return 1;
    }
    send("printf 'hello 世界\\n'\r");
    if (!until([&] { return blocks.size() == 1; }) || blocks[0].command != "printf 'hello 世界\\n'" ||
        blocks[0].output != "hello 世界\n" || blocks[0].status != 0) {
        std::cerr << "Bad capture: " << t->text() << "\n";
        return 2;
    }
    send("cd /usr && false\r");
    if (!until([&] { return blocks.size() == 2; }) || blocks[1].status != 1 || blocks[1].cwd != "/" ||
        t->cwd() != "/usr")
        return 3;
    send("sleep 0.15\r");
    if (!until([&] { return t->busy(); }) || !until([&] { return blocks.size() == 3; }) ||
        blocks[2].duration_ms < 100)
        return 4;
    send("printf tail\r");
    if (!until([&] { return blocks.size() == 4; }) || blocks[3].output != "tail")
        return 6;
    send(" echo private\r");
    if (!until([&] { return blocks.size() == 5; }) || !blocks[4].command.empty())
        return 7;
    // Check line endings at a fixed PTY size. Changing the size while
    // readline is repainting can overwrite part of an unfinished row.
    for (const auto &[cmd, expected] :
         std::vector<std::pair<std::string, std::string>>{{"printf 'one\\ntwo'", "one\ntwo"},
                                                          {"printf 'one\\ntwo\\n'", "one\ntwo\n"},
                                                          {"printf 'one\\n\\n'", "one\n\n"},
                                                          {"printf '\\n'", "\n"},
                                                          {"true", ""}}) {
        const auto count = blocks.size();
        send((cmd + "\r").c_str());
        if (!until([&] { return blocks.size() == count + 1; }) || blocks.back().output != expected)
            return 9;
    }
    // Even returning to the same width cannot authenticate old row numbers.
    // Do not consult row_current between the two resizes.
    auto old_id = blocks.back().id;
    auto cols = vte_terminal_get_column_count(t->vte);
    if (!t->row_current(old_id) || t->row_current(0))
        return 12;
    gtk_window_set_default_size(window, 530, 450);
    if (!until([&] { return vte_terminal_get_column_count(t->vte) < cols; }))
        return 13;
    gtk_window_set_default_size(window, 830, 450);
    if (!until([&] { return vte_terminal_get_column_count(t->vte) == cols; }) || t->row_current(old_id))
        return 14;
    auto count_after_resize = blocks.size();
    send("echo fresh\r");
    if (!until([&] { return blocks.size() == count_after_resize + 1; }) ||
        !t->row_current(blocks.back().id) || t->row_current(old_id))
        return 15;

    // Block view grows while a command runs and shrinks after it completes.
    // Exercise short commands under the same repeated PTY size changes.
    t->started = [&] { vte_terminal_set_size(t->vte, 80, 28); };
    for (int i = 0; i < 8; ++i) {
        vte_terminal_set_size(t->vte, 80, 3);
        const auto count = blocks.size();
        const auto value = "record-" + std::to_string(i);
        send(("echo " + value + "\r").c_str());
        if (!until([&] { return blocks.size() == count + 1; }) || blocks.back().output != value + "\n")
            return 8;
    }
    send("exit\r");
    if (!until([&] { return !t->alive(); }))
        return 5;
    gtk_window_destroy(window);
    // Replacing the directory between review and async terminal startup
    // must not start the shell in the replacement or fallback directory.
    auto pinned = std::filesystem::path(temp) / "task";
    std::filesystem::create_directory(pinned);
    int fd = open(pinned.c_str(), O_PATH | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
        return 10;
    std::filesystem::rename(pinned, std::filesystem::path(temp) / "old");
    std::filesystem::create_directory(pinned);
    auto other = std::make_shared<Terminal>();
    auto *second = GTK_WINDOW(gtk_window_new());
    gtk_window_set_child(second, other->widget());
    gtk_window_present(second);
    int status = -1;
    other->exited = [&](int code) { status = code; };
    other->spawn(pinned.string(), {"/bin/sh", "-c", "touch unexpected"}, false, fd);
    close(fd);
    if (!until([&] { return status != -1; }) || !WIFEXITED(status) || WEXITSTATUS(status) != 125 ||
        std::filesystem::exists(pinned / "unexpected"))
        return 11;
    gtk_window_destroy(second);
    std::filesystem::remove_all(temp);
    g_free(temp);
}
