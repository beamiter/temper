#pragma once
#include <cstddef>
#include <gtk/gtk.h>
#include <json-glib/json-glib.h>
#include <memory>

namespace temper {
class EvaChannel;
void eva_inbox(GtkWindow *parent, std::shared_ptr<EvaChannel> channel);
void eva_inbox_observe(const std::shared_ptr<EvaChannel> &channel, JsonObject *message);
// Unread notices and undecided proposals. Watching a goal needs no attention.
std::size_t eva_inbox_count(const std::shared_ptr<EvaChannel> &channel);
} // namespace temper
