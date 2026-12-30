#pragma once
#include "eva_materials.hpp"

namespace temper::task_context {
using Transfer = std::function<bool(GtkWindow *, const materials::Packet &)>;

// Edits belong to the task, not the dialog. Copying is a separate local action.
void show(GtkWindow *parent, const std::string &name, std::shared_ptr<materials::Packet> draft,
          Transfer transfer = {});
} // namespace temper::task_context
