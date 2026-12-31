#pragma once
#include "card_enter.hpp"
#include "terminal.hpp"
#include <optional>
#include <string_view>

namespace temper {
std::optional<std::string> clipboard_draft(std::string_view input);
void paste_prompt(GtkWindow *window, const std::shared_ptr<Terminal> &term, std::function<bool()> same_pane,
                  std::function<void(std::string)> notice);
bool pending_paste_key(GtkWindow *window, guint keyval, guint code, int mods, bool bound, CardEnter &held,
                       bool paste = false);
} // namespace temper
