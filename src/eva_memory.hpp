#pragma once
#include <gtk/gtk.h>
#include <memory>

namespace temper {
class EvaChannel;
void eva_memory(GtkWindow *parent, std::shared_ptr<EvaChannel> channel);
} // namespace temper
