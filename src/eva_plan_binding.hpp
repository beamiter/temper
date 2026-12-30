#pragma once
#include "eva_inbox.hpp"
#include <functional>
#include <utility>

namespace temper::plans {
std::string suggestion_text(const EvaSuggestion &item);

// The returned callback refreshes the chooser without keeping it alive.
std::function<void()> choose_suggestion(GtkWindow *parent, std::shared_ptr<EvaChannel> channel,
                                        std::vector<std::pair<std::string, std::string>> nodes,
                                        std::string scope, std::function<bool()> current,
                                        std::function<void(std::string, EvaSuggestionPtr)> bind);
} // namespace temper::plans
