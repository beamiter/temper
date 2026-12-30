#pragma once
#include "vim_picker.hpp"
#include <gtk/gtk.h>

namespace temper::vim {
void show_peek(GtkWindow *parent, const Target &item, const Peek &result, std::function<void()> jump,
               std::function<void()> diff = {});
} // namespace temper::vim
