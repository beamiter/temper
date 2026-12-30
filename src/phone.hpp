#pragma once
#include "terminal.hpp"
#include <json-glib/json-glib.h>
#include <optional>

namespace temper {
bool phone_enabled();
GtkWidget *phone_control(GtkWindow *parent, std::function<std::shared_ptr<Terminal>()> target,
                         std::function<void(std::string)> notify);
void toggle_phone(GtkWindow *parent);
std::optional<std::string> phone_input(JsonObject *input);
} // namespace temper
