#pragma once
#include <gtk/gtk.h>
#include <string>
#include <vector>

namespace temper {
struct NotebookSegment {
    std::string text, language;
    bool code = false, runnable = false;
};
bool is_notebook_path(const std::string &path);
std::vector<NotebookSegment> parse_notebook(const std::string &markdown);
// The initial directory only locates the notebook. Cells run next to the file.
void notebook(GtkWindow *parent, std::string initial_dir, std::string file = {},
              std::string shell = "/bin/bash");
} // namespace temper
