#include "task_plan.hpp"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <glib.h>
#include <stdexcept>
#include <sys/stat.h>

using namespace temper;
namespace fs = std::filesystem;
int main() {
    auto *root = g_dir_make_tmp("temper-tasks-XXXXXX", nullptr);
    assert(root);
    g_setenv("XDG_STATE_HOME", root, true);
    const std::string cwd = "/local/project";
    const TaskPlan plan{{"Build", "printf 'hello'", "true"}, {"发布", "echo test", "", true}};
    auto rejects = [](auto test) {
        try {
            test();
        } catch (const std::exception &) {
            return;
        }
        throw std::runtime_error("Invalid task list accepted");
    };
    assert(task_lists(cwd).empty());
    save_task_plan(cwd, "Build jobs", plan);
    assert(task_lists(cwd) == std::vector<std::string>{"Build jobs"});
    assert(task_lists("/elsewhere").empty());
    rejects([&] { load_task_plan("/elsewhere", "Build jobs"); });
    assert(load_task_plan(cwd, "Build jobs") == plan);
    rejects([&] { save_task_plan(cwd, "../another", plan); });
    rejects([&] { save_task_plan(cwd, "blank", {}); });
    rejects([&] { save_task_plan(cwd, "overflow", TaskPlan(49, plan.front())); });
    assert(!valid_draft({"", "printf ok", ""}));
    assert(!valid_draft({"test", "echo\ninvalid", ""}));
    assert(!valid_draft({"test", "test", std::string(4097, 'x')}));
    assert(!valid_draft({"test", "echo \u202ethis", ""}));
    assert(!valid_draft({"test", std::string("t\0e", 3), ""}));
    auto storage = fs::path(root) / "temper" / "task-plans";
    auto file = fs::directory_iterator(storage)->path() / "Build jobs.toml";
    struct stat st{};
    assert(stat(file.c_str(), &st) == 0 && !(st.st_mode & 0077));
    auto read = [&] { load_task_plan(cwd, "Build jobs"); };
    auto bad = [&](const std::string &text) {
        std::ofstream(file) << text;
        rejects(read);
    };
    bad("this is not toml");
    std::string header = "version=1\ndirectory='/local/project'\n";
    std::string item = "[[tasks]]\nname='demo'\ncommand='true'\ncheck=''\n";
    TaskPlan legacy{{"demo", "true", ""}};
    std::ofstream(file) << header << item;
    assert(load_task_plan(cwd, "Build jobs") == legacy && !legacy.front().isolated);
    std::ofstream(file) << header << item << "isolated=false\n";
    assert(load_task_plan(cwd, "Build jobs") == legacy);
    std::ofstream(file) << header << item << "isolated=true\n";
    legacy.front().isolated = true;
    assert(load_task_plan(cwd, "Build jobs") == legacy);
    for (auto *value : {"'true'", "1", "0", "[]", "{}"})
        bad(header + item + "isolated=" + value + "\n");
    for (auto *extra : {"approved=true", "base_commit='abc'", "branch='feature'", "worktree='/tmp'",
                        "phase='verified'", "result='passed'"})
        bad(header + item + "isolated=true\n" + extra + "\n");
    bad(header + item + "approved=true\n");
    bad(header + "continue_on_failure=true\n" + item);
    bad(header + item + "[[tasks]]\nname='incomplete'\n");
    bad(header + item + "[[tasks]]\ncommand='true'\nname='test'\ncheck=false\n");
    bad("version=1\ndirectory='/another/project'\n" + item);
    bad("version=2\ndirectory='/local/project'\n" + item);
    save_task_plan(cwd, "Build jobs", plan);
    fs::permissions(file, fs::perms::others_read, fs::perm_options::add);
    rejects(read);
    rejects([&] { save_task_plan(cwd, "Build jobs", plan); });
    fs::remove(file);
    fs::create_symlink("/dev/null", file);
    rejects(read);
    rejects([&] { save_task_plan(cwd, "Build jobs", plan); });
    fs::remove_all(root);
    g_free(root);
}
