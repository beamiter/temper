#pragma once
#include <gtk/gtk.h>
#include <string>

namespace temper::excerpt {
// Called only from a local source preview that has already been approved.
void review_git(GtkWindow *parent, const std::string &absolute, bool blame);
} // namespace temper::excerpt
