#pragma once
#include <gtk/gtk.h>
#include <string>
#include <vector>

namespace temper {
struct NotebookSegment {
    std::string text, language;
    bool code = false, runnable = false;
};
std::vector<NotebookSegment> parse_notebook(const std::string &markdown);
void notebook(GtkWindow *parent, std::string cwd, std::string file = {}, std::string shell = "/bin/bash");
} // namespace temper
