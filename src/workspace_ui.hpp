#pragma once
#include "workspace_context.hpp"
#include <functional>
#include <gtk/gtk.h>
#include <memory>

namespace temper::workspace {
using Review = std::function<void(std::shared_ptr<const Context>)>;
// Without an Eva draft this is a standalone, local reader.
GtkWindow *browse_materials(GtkWindow *parent, const std::string &project = {}, const std::string &task = {},
                            GtkTextBuffer *question = nullptr, Review review = {});
} // namespace temper::workspace
