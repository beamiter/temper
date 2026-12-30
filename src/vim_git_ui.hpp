#pragma once
#include "vim_git.hpp"
#include <gtk/gtk.h>

namespace temper::vim_git {
GtkWindow *compare_dialog(GtkWindow *parent, const std::string &root, const std::string &ref);
void show_hunk(GtkWindow *parent, const std::string &path, const std::string &oid, const Hunk &hunk);
} // namespace temper::vim_git
