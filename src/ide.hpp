#pragma once
#include "terminal.hpp"

#include <optional>
#include <vector>

namespace temper {
enum class IdeAction {
    GoTo,
    Back,
    Forward,
    NextDiagnostic,
    PreviousDiagnostic,
    PreviousBuffer,
    NextBuffer,
    Save,
    SaveAll,
    CloseBuffer,
    VerticalSplit,
    HorizontalSplit,
    Explorer,
    Quickfix,
    OpenFileDialog,
    QuickOpen,
    Search,
    Build
};
std::optional<IdeAction> ide_shortcut(const Config &cfg, guint key, guint mods);
bool ide_action(const std::shared_ptr<Terminal> &term, GtkWindow *parent, IdeAction action);
void ide_native(const std::shared_ptr<Terminal> &term, GtkOverlay *surface, std::vector<std::string> &argv);
GtkWidget *ide_toolbar(std::shared_ptr<Terminal> term, GtkWindow *parent, std::function<void()> changes,
                       std::function<void(const std::string &)> history);
GtkWidget *vim_language_menu(const std::shared_ptr<Terminal> &term, GtkWindow *parent, GtkWidget *status);
} // namespace temper
