#pragma once
#include "terminal.hpp"
#include <json-glib/json-glib.h>
#include <optional>

namespace temper {
struct PhoneCards {
    const std::vector<Block> *blocks = nullptr;
    GtkWidget *list = nullptr;
};
bool phone_enabled();
GtkWidget *phone_control(GtkWindow *parent, std::function<std::shared_ptr<Terminal>()> target,
                         std::function<void(std::string)> notify, std::function<PhoneCards()> cards);
void phone_completed(GtkWindow *parent, const Terminal *terminal, const Block &block);
void toggle_phone(GtkWindow *parent);
std::optional<std::string> phone_input(JsonObject *input);
} // namespace temper
