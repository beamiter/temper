#include "notebook.hpp"
#include <cassert>
#include <stdexcept>

int main() {
    using temper::parse_notebook;
    auto segments =
        parse_notebook("# Notebook\n```bash\r\nprintf hello\r\n```\r\n```Python\nprint(42)\n```\n```\necho "
                       "yes\n```\n```sh\nfalse");
    assert(segments.size() == 5);
    assert(!segments[0].code);
    assert(segments[1].runnable && segments[1].text == "printf hello\n");
    assert(!segments[2].runnable && segments[2].code);
    assert(segments[3].runnable);
    assert(!segments[4].runnable);
    assert(!parse_notebook("```sh\necho \u202Etest\n```")[0].runnable);
    assert(!parse_notebook("```bash\n\x1b[0m\n```")[0].runnable);
    for (auto &lang : {"SH", "shell", "bash", "fish", "zsh", "powershell", "pwsh"})
        assert(parse_notebook(std::string("```") + lang + "\ntrue\n```")[0].runnable);
    auto rejected = [](std::string input) {
        try {
            parse_notebook(input);
        } catch (const std::runtime_error &) {
            return true;
        }
        return false;
    };
    assert(rejected(std::string(1 << 21, '#')));
    assert(rejected(std::string("a\0b", 3)));
    std::string many;
    for (int i = 0; i < 129; ++i)
        many += "```sh\ntrue\n```\n";
    assert(rejected(many));
}
