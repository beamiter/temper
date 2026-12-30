#pragma once
#include "review.hpp"

namespace temper {
enum class ReportStyle { Redacted, Commands, Original };
void preview_report(GtkWindow *parent, std::function<Selection()> current);
std::string write_report(const std::string &data, bool json);
std::string export_report(const Selection &items, bool json, ReportStyle style);
} // namespace temper
