#pragma once
#include "saved_windows_ui.hpp"

namespace temper {
// A launch-time comparison value. Never inherited by a terminal process.
inline constexpr char reviewed_window_env[] = "TEMPER_REVIEWED_WINDOW";
std::vector<SavedWindow> saved_window_list();
std::string check_saved_window(const SavedWindow &reviewed, unsigned tab);
} // namespace temper
