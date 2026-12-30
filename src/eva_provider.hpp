#pragma once
#include "eva_channel.hpp"

namespace temper {
void eva_provider(GtkWindow *parent, std::shared_ptr<EvaChannel> channel);
// Opens a confirmation for this shared profile. Never changes mode on its own.
void eva_pause_cloud(GtkWindow *parent, std::shared_ptr<EvaChannel> channel);
} // namespace temper
