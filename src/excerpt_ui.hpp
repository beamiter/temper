#pragma once
#include "excerpt.hpp"
#include <functional>
#include <gtk/gtk.h>

namespace temper::excerpt {
// Switch the active collection when terminal focus changes. A null owner
// disables collections. Destroying the owner drops its in-memory collection.
void focus(GtkWindow *parent, GtkWidget *owner);
void clear(GtkWidget *owner);

using Selection = std::function<Segment()>;
using Report = std::function<void(const std::string &)>;
// Bind once when the preview is created. Enable only for loaded text.
GtkWidget *menu(GtkWindow *parent, std::function<std::string()> path, GtkWidget *view, Selection selected,
                Report report);
} // namespace temper::excerpt
