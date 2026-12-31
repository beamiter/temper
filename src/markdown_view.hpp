#pragma once
#include "markdown_preview.hpp"
#include <gtk/gtk.h>

namespace temper::local::markdown {
// A floating child for a vertical scroller. No references to blocks are retained.
GtkWidget *render(const Blocks &blocks);
} // namespace temper::local::markdown
