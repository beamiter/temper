#pragma once
#include <cstddef>
#include <gtk/gtk.h>
#include <json-glib/json-glib.h>
#include <memory>
#include <string>
#include <vector>

namespace temper {
class EvaChannel;
// A proposal belongs to one live channel. Keep the original pointer for
// binding and approval, even if another proposal displays identical text.
struct EvaSuggestion {
    std::string id, digest, title, goal, explanation;
};
using EvaSuggestionPtr = std::shared_ptr<const EvaSuggestion>;
std::vector<EvaSuggestionPtr> eva_suggestions(const std::shared_ptr<EvaChannel> &channel);
// Guard before sending a binding request. A guarded suggestion can still be
// bound again or declined. Consume exactly once, before sending approval.
bool eva_guard_suggestion(const std::shared_ptr<EvaChannel> &channel, const EvaSuggestionPtr &suggestion);
bool eva_consume_suggestion(const std::shared_ptr<EvaChannel> &channel, const EvaSuggestionPtr &suggestion);

void eva_inbox(GtkWindow *parent, std::shared_ptr<EvaChannel> channel);
void eva_inbox_observe(const std::shared_ptr<EvaChannel> &channel, JsonObject *message);
// Unread notices and undecided proposals. Watching a goal needs no attention.
std::size_t eva_inbox_count(const std::shared_ptr<EvaChannel> &channel);
} // namespace temper
