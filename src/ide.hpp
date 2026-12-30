#pragma once
#include "terminal.hpp"

namespace temper {
GtkWidget *ide_toolbar(std::shared_ptr<Terminal> term, GtkWindow *parent);
}
