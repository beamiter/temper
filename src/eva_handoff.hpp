#pragma once
#include "eva_channel.hpp"

namespace temper {
void eva_handoff(GtkWindow *parent, const std::shared_ptr<EvaChannel> &channel, JsonObject *message,
                 const std::string &cwd);
}
