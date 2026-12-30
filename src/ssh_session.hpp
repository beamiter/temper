#pragma once
#include "terminal.hpp"
#include <optional>

namespace temper::ssh_session {
struct Target {
    std::string executable, address, port, runtime;
    bool multiplex = false, reconnect = false;

    // Both the picker and all in-place attempts use the same validation gate.
    std::optional<std::vector<std::string>> arguments(bool retry = false) const;
};

// Observe a tab's direct OpenSSH process. No other shell or PTY proxy is inserted.
void watch(const Target &target, const std::string &cwd, const std::shared_ptr<Terminal> &terminal,
           GtkWidget *pane, std::function<bool()> attached);
} // namespace temper::ssh_session
