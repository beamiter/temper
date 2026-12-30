#pragma once
#include "eva_channel.hpp"

namespace temper {
void eva_reports(GtkWindow *parent, std::shared_ptr<EvaChannel> channel);
} // namespace temper
