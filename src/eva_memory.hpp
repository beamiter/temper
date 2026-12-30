#pragma once
#include <gtk/gtk.h>
#include <json-glib/json-glib.h>
#include <memory>

namespace temper {
class EvaChannel;
void eva_memory_observe(const std::shared_ptr<EvaChannel> &channel, JsonObject *message);
void eva_memory(GtkWindow *parent, std::shared_ptr<EvaChannel> channel);
} // namespace temper
