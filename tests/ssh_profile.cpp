// Only local TOML and literal alias parsing. No SSH client is invoked.
#include "ssh_profile.hpp"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <glib.h>

int main() {
    using namespace temper::ssh_profile;
    namespace fs = std::filesystem;
    g_autofree char *base = g_dir_make_tmp("temper-ssh-profiles-XXXXXX", nullptr);
    assert(base);
    const auto cfg = (fs::path(base) / "config.toml").string();
    const auto aliases = (fs::path(base) / "aliases").string();
    std::ofstream(aliases) << "Host another another *.invalid\n";
    assert(!indexed(cfg, 1));
    assert(picker(cfg, aliases).size() == 1);

    std::ofstream(cfg) << R"(
[[remote_hosts]]
host = "first.invalid"
name = "Development"
user = "dev"
ssh_args = ["-p", "2222"]
multiplex = true
reconnect = true

[[remote_hosts]]
host = "container"
docker = true

[[remote_hosts]]
host = "third.invalid"
ssh_args = ["-v"]

[[remote_hosts]]
host = "fourth.invalid"

[[remote_hosts]]
host = "-invalid"

[[remote_hosts]]
host = "sixth.invalid"
user = 7

[[remote_hosts]]
name = "missing host"

[[remote_hosts]]
host = "eighth.invalid"
ssh_args = ["-p", "65536"]

[[remote_hosts]]
host = "2001:db8::9"
deploy = "off"

[[remote_hosts]]
host = "tenth.invalid"
)";
    auto first = indexed(cfg, 1);
    assert(first && first->name == "Development" && first->target == "dev@first.invalid");
    assert(first->port == "2222" && first->multiplex && first->reconnect);
    for (unsigned n : {0, 2, 3, 5, 6, 7, 8, 10})
        assert(!indexed(cfg, n));
    auto fourth = indexed(cfg, 4);
    assert(fourth && fourth->target == "fourth.invalid" && fourth->port.empty());
    assert(!fourth->multiplex && !fourth->reconnect);
    auto ninth = indexed(cfg, 9);
    assert(ninth && ninth->target == "2001:db8::9");
    auto choices = picker(cfg, aliases);
    assert(choices.size() == 5 && choices[1].target == fourth->target);
    assert(choices[3].target == "tenth.invalid" && choices[4].target == "another");

    // A shortcut cannot silently downgrade an unsupported transport,
    // session or launch option to a different plain SSH login.
    for (auto field :
         {R"(deploy = "incognito")", R"(session = "other")", R"(remote_shell = "jsh")", "reconnect = true",
          R"(user = "user@other")", R"(ssh_args = ["-p", "22", "--"])", R"(ssh_args = ["-p", 22])",
          R"(docker = "false")", R"(port = 2222)", R"(name = "bad\nname")", R"(name = "   ")"}) {
        std::ofstream(cfg) << "[[remote_hosts]]\nhost = 'test.invalid'\n" << field << '\n';
        assert(!indexed(cfg, 1));
    }
    std::ofstream(cfg) << "[[remote_hosts]]\nhost = 'changed.invalid'\n";
    auto changed = indexed(cfg, 1);
    assert(changed && changed->target == "changed.invalid");
    assert(!indexed(cfg, 2));
    std::ofstream(cfg) << "[[broken";
    assert(!indexed(cfg, 1));
    fs::remove(cfg);
    fs::remove(aliases);
    fs::remove(base);
}
