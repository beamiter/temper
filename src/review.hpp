#pragma once
#include "history.hpp"
#include <functional>
#include <gtk/gtk.h>

namespace temper {
using Selection = std::vector<const Block *>;
std::string compare_outputs(const Block &before, const Block &after);
std::string selected_document(const Selection &items, bool json);
void review(GtkWindow *parent, std::vector<Block> blocks, int selected,
            std::function<void(std::string)> paste);
} // namespace temper
