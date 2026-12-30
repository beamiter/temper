#pragma once
#include "terminal.hpp"
#include "vim_picker.hpp"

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
std::vector<vim::Shortcut> ide_shortcuts(const Config &cfg,
                                         std::function<bool(guint, guint)> global_override);
namespace project_search {
struct FileIndex;
}
void forget_ide_index(const std::shared_ptr<Terminal> &term);
struct IdeProject {
    std::function<void()> changes;
    std::function<void(const std::string &)> history;
    std::function<bool()> is_private;
    std::function<std::vector<vim::Shortcut>()> shortcuts;
    std::shared_ptr<project_search::FileIndex> index{};
};
GtkWidget *ide_toolbar(std::shared_ptr<Terminal> term, GtkWindow *parent, IdeProject project);
GtkWidget *vim_language_menu(const std::shared_ptr<Terminal> &term, GtkWindow *parent, GtkWidget *status);
} // namespace temper
