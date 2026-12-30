#pragma once
#include <functional>
#include <gtk/gtk.h>
#include <string>
#include <vector>

namespace temper::session {
// A validated preorder traversal. Deliberately no command, environment,
// conversation, remote profile, history ID or session ID fields.
struct Node {
    std::string type, cwd;
    int position = 0;
    bool active = false;
};
struct Page {
    std::string name;
    bool pinned = false, marked = false, zoom = false, active = false;
    std::vector<Node> nodes;
    bool privacy = false;
};
using Snapshot = std::vector<Page>;
struct Preview {
    std::string source;
    Snapshot pages;
    unsigned panes = 0, home_substitutions = 0;
};

Preview read_layout(const std::string &path);
void choose_layout(GtkWindow *parent, std::function<void(Preview)> accept);
} // namespace temper::session
