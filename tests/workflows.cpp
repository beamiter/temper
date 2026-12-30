#include "workflows.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <stdexcept>

using namespace temper;
namespace fs = std::filesystem;

int main() {
    auto temp = g_dir_make_tmp("temper-workflows-XXXXXX", nullptr);
    assert(temp);
    fs::path root(temp);
    g_free(temp);
    auto user = root / "temper/workflows", extra = root / "extra";
    fs::create_directories(user);
    fs::create_directory(extra);
    g_setenv("XDG_CONFIG_HOME", root.c_str(), true);
    g_setenv("XDG_DATA_HOME", root.c_str(), true);
    g_setenv("XDG_DATA_DIRS", root.c_str(), true);
    g_setenv("TEMPER_WORKFLOW_DIR", extra.c_str(), true);
    std::ofstream(user / "find.yml") << R"(name: Search text
description: Search recursively
command: "rg {{ pattern }} {路径} {{a,b}}"
tags: [search]
args:
  - name: pattern
  - name: 路径
    description: Directory
    default: "."
)";
    std::ofstream(extra / "search.toml") << "name='Search text'\ncommand='shadowed'\n";
    std::ofstream(extra / "report.TOML") << R"(name="Report"
command="awk '{{print $1}' {{log}}"
[[args]]
name="log"
default=""
)";
    fs::create_symlink(user / "find.yml", user / "symlink.yaml");
    std::ofstream(user / "bad.yml") << "name: Bad\ncommand: [not, scalar]";
    std::ofstream(user / "wrong.toml") << "name='Wrong'\ncommand='x'\n[[args]]\nname=' a '";
    std::ofstream(user / "unsafe.yaml") << "name: unsafe\ncommand: \"hello\\nworld\"\n";
    auto lib = discover_workflows();
    assert(lib.entries.size() == 2 && lib.skipped == 4);
    auto &search = lib.entries[0];
    assert(search.tags.size() == 1 && search.tags.front() == "search");
    assert(render_workflow(search, {{"pattern", "foo"}}) == "rg foo . {a,b}");
    assert(render_workflow(search, {{"pattern", "foo"}, {"路径", ""}}) == "rg foo  {a,b}");
    assert(render_workflow(lib.entries[1], {}) == "awk '{{print $1}' ");
    for (auto invalid : {"", "　", "\n", "abc\033", "a\u202eb", "a\u200bb"}) {
        try {
            render_workflow(search, {{"pattern", invalid}});
            assert(false);
        } catch (const std::runtime_error &) {
        }
    }
    search.command = "{{pattern}}{{pattern}}";
    try {
        render_workflow(search, {{"pattern", std::string(40000, 'a')}});
        assert(false);
    } catch (const std::runtime_error &) {
    }
    fs::remove_all(root);
}
