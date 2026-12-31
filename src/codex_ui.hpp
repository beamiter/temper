#pragma once
#include <gtk/gtk.h>
#include <string>

namespace temper::codex {
void browse(GtkWindow *parent, const std::string &project);
} // namespace temper::codex
