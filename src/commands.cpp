#include "agent_cli.hpp"
#include "block_filter.hpp"
#include "block_menu.hpp"
#include "codex_ui.hpp"
#include "diagnostics.hpp"
#include "eva_ui.hpp"
#include "excerpt_ui.hpp"
#include "git_changes.hpp"
#include "git_history.hpp"
#include "gitbar.hpp"
#include "ide.hpp"
#include "key_aliases.hpp"
#include "managed.hpp"
#include "notebook.hpp"
#include "phone.hpp"
#include "prompt_paste.hpp"
#include "quick.hpp"
#include "remote.hpp"
#include "review.hpp"
#include "tasks.hpp"
#include "wallpaper.hpp"
#include "window.hpp"
#include "workflows.hpp"
#include "workspace_search_ui.hpp"
#include "workspace_ui.hpp"
#include <algorithm>
#include <sstream>

namespace temper {
using namespace std;
using namespace ui;
namespace {
// Mark the actual winning binding, including user overrides and conflicts.
struct PasteShortcut {
    Action run;
    void operator()() const { run(); }
};

pair<guint, guint> binding(const string &chord) {
    guint mods = 0;
    istringstream input(chord);
    string part;
    while (getline(input, part, '+')) {
        if (part == "Ctrl" || part == "Control")
            mods |= GDK_CONTROL_MASK;
        else if (part == "Shift")
            mods |= GDK_SHIFT_MASK;
        else if (part == "Alt")
            mods |= GDK_ALT_MASK;
        else if (part == "Super")
            mods |= GDK_SUPER_MASK;
        else {
            if (part == "PageDown")
                part = "Page_Down";
            if (part == "PageUp")
                part = "Page_Up";
            if (part == "Space")
                part = "space";
            guint val = part.size() == 1 ? gdk_unicode_to_keyval(static_cast<guchar>(part[0]))
                                         : gdk_keyval_from_name(part.c_str());
            return {gdk_keyval_to_lower(val), mods};
        }
    }
    return {0, 0};
}
constexpr guint shift = GDK_CONTROL_MASK | GDK_SHIFT_MASK;
const struct {
    string id, title;
    guint key, mods;
    IdeAction action;
} bindings[] = {
    {"vim_goto_line", "Go to line", GDK_KEY_g, shift, IdeAction::GoTo},
    {"vim_navigate_back", "Back in jump history", GDK_KEY_Left, GDK_ALT_MASK, IdeAction::Back},
    {"vim_navigate_forward", "Forward in jump history", GDK_KEY_Right, GDK_ALT_MASK, IdeAction::Forward},
    {"vim_next_diagnostic", "Next diagnostic", GDK_KEY_F8, 0, IdeAction::NextDiagnostic},
    {"vim_previous_diagnostic", "Previous diagnostic", GDK_KEY_F8, GDK_SHIFT_MASK,
     IdeAction::PreviousDiagnostic},
    {"vim_previous_buffer", "Previous buffer", GDK_KEY_Page_Up, shift, IdeAction::PreviousBuffer},
    {"vim_next_buffer", "Next buffer", GDK_KEY_Page_Down, shift, IdeAction::NextBuffer},
    {"vim_save", "Save current buffer", GDK_KEY_s, GDK_CONTROL_MASK, IdeAction::Save},
    {"vim_save_all", "Save all buffers", GDK_KEY_s, shift, IdeAction::SaveAll},
    {"vim_close_buffer", "Close buffer", GDK_KEY_w, shift, IdeAction::CloseBuffer},
    {"vim_open_file", "Open file dialog", GDK_KEY_o, shift, IdeAction::OpenFileDialog},
    {"vim_quick_open", "Quick open", GDK_KEY_p, shift, IdeAction::QuickOpen},
    {"vim_project_search", "Search project", GDK_KEY_f, shift, IdeAction::Search},
    {"vim_build", "Build project", GDK_KEY_b, shift, IdeAction::Build},
};

string chord_label(guint key, guint mods) {
    string label;
    if (mods & GDK_CONTROL_MASK)
        label += "Ctrl+";
    if (mods & GDK_SHIFT_MASK)
        label += "Shift+";
    if (mods & GDK_ALT_MASK)
        label += "Alt+";
    return label + (key == GDK_KEY_Page_Down ? "PageDown"
                    : key == GDK_KEY_Page_Up ? "PageUp"
                                             : gdk_keyval_name(gdk_keyval_to_upper(key)));
}
} // namespace

vector<vim::Shortcut> ide_shortcuts(const Config &cfg, function<bool(guint, guint)> global_override) {
    vector<vim::Shortcut> results;
    for (const auto &item : bindings) {
        auto it = cfg.keybindings.find(item.id);
        bool custom = it != cfg.keybindings.end();
        string label = custom ? it->second : chord_label(item.key, item.mods);
        auto [key, mods] = custom ? binding(label) : pair{item.key, item.mods};
        string status;
        if (label.empty())
            status = "Disabled";
        else if (!key || key == GDK_KEY_VoidSymbol)
            status = "Invalid key";
        else if (global_override && global_override(key, mods))
            status = "Workspace override";
        else if (ide_shortcut(cfg, key, mods) != item.action)
            status = "Vim shortcut conflict";
        else if (custom)
            status = "Custom";
        results.push_back({item.title, item.id, label, status});
    }
    return results;
}

optional<IdeAction> ide_shortcut(const Config &cfg, guint key, guint mods) {
    const auto chord = pair{gdk_keyval_to_lower(key), mods};
    optional<IdeAction> fallback;
    for (const auto &item : bindings) {
        if (auto it = cfg.keybindings.find(item.id); it != cfg.keybindings.end()) {
            if (!it->second.empty() && binding(it->second) == chord)
                return item.action;
        } else if (chord == pair{item.key, item.mods}) {
            fallback = item.action;
        }
    }
    return fallback;
}

WorkflowInsert workflow_target(weak_ptr<Terminal> source, function<Pane *()> current) {
    return [source, current = std::move(current)](const string &command) -> optional<string> {
        auto terminal = source.lock();
        auto *pane = current();
        if (!terminal || !pane || pane->term != terminal)
            return "The original terminal is no longer available or active.";
        if (pane->tab->privacy || pane->external)
            return "Workflows require a non-private local shell.";
        if (!terminal->alive() || !vte_terminal_get_input_enabled(terminal->vte))
            return "The original shell is not accepting input.";
        if (terminal->busy())
            return "The original shell is busy. Wait for the prompt and try again.";
        if (!safe_history_text(command))
            return "Check the command for unsafe or invalid characters.";
        terminal->paste(command);
        gtk_widget_grab_focus(terminal->widget());
        return nullopt;
    };
}
bool Window::overrides_ide(guint key, guint mods) const {
    auto chord = pair{gdk_keyval_to_lower(key), mods};
    return shortcuts.contains(chord) && ranges::any_of(cfg.keybindings, [&](const auto &item) {
               return !item.first.starts_with("vim_") && binding(item.second) == chord;
           });
}

void Window::setup_commands() {
    commands.clear();
    shortcuts.clear();
    set<string> overridden;
    auto bind = [this, &overridden](string id, string title, string keys, Action action) {
        auto i = cfg.keybindings.find(id);
        if (i == cfg.keybindings.end()) {
            for (const auto &alias : aliases_for(id)) {
                i = cfg.keybindings.find(alias);
                if (i != cfg.keybindings.end())
                    break;
            }
        }
        if (i != cfg.keybindings.end()) {
            keys = i->second;
            overridden.insert(id);
        }
        commands.push_back({id, title, keys, action});
    };
    bind("new_tab", "New tab · 新建标签", "Ctrl+Shift+T", [this] { new_tab(); });
    if (!launch.safe)
        for (string name : {"Shell", "Unified", "Block", "Chat"}) {
            auto m = name;
            m[0] = g_ascii_tolower(m[0]);
            bind("new_" + m + "_tab", "New " + name + " tab", "", [this, m] { new_tab(m); });
        }
    bind("close_pane_or_tab", "Close pane or tab · 关闭窗格", "Ctrl+Shift+W", [this] { close(active()); });
    bind("close_tab", "Close entire tab · 关闭整个标签", "", [this] { confirm_close_tab(current); });
    for (auto [action, title] :
         vector<pair<string, string>>{{"cycle_pane_focus_forward", "Focus next pane · 下一窗格"},
                                      {"cycle_pane_focus_backward", "Focus previous pane · 上一窗格"},
                                      {"equalize_panes", "Equalize pane sizes · 均分窗格"},
                                      {"swap_panes", "Swap with next pane · 交换窗格"},
                                      {"move_tab_left", "Move tab left · 左移标签"},
                                      {"move_tab_right", "Move tab right · 右移标签"}})
        bind(action, title, "", [this, action] { rearrange(action); });
    bind("copy", "Copy · 复制", "Ctrl+Shift+C", [this] { copy_selected(false); });
    bind("paste", "Paste · 粘贴", "Ctrl+Shift+V", [this] {
        auto *p = active();
        if (p->index >= 0 && (p->mode == "block" || p->mode == "chat"))
            navigate(p, -1);
        if (p->external || p->term->busy()) {
            vte_terminal_paste_clipboard(p->term->vte);
            return;
        }
        paste_prompt(
            win, p->term,
            [this, p, privacy = p->tab->privacy] {
                return !closing && has(p) && active() == p && p->tab->privacy == privacy;
            },
            [this](string message) { notify(std::move(message)); });
    });
    bind("copy_current_directory", "Copy current directory · 复制当前目录", "", [this] {
        if (current->privacy || active()->external)
            notify("Directory not available");
        else {
            copy(stack, cwd());
            notify("Directory copied");
        }
    });
    bind("toggle_command_palette", "Command palette · 命令面板", "Ctrl+Shift+P", [this] { palette(); });
    bind("toggle_search", "Find · 查找文本", "Ctrl+Shift+F", [this] { search(); });
    bind("toggle_debug_dashboard", "Debug dashboard · 诊断信息", "F12",
         [this] { diagnostics(win, groups, active()); });
    bind("open_history_palette", "Command history · 命令历史", "Ctrl+Shift+H", [this] { palette("@"); });
    bind("cross_block_search", "Search blocks · 跨块搜索", "Ctrl+Shift+G", [this] { browse(active(), -1); });
    bind("toggle_block_filter", "Filter block output · 筛选命令块输出", "Alt+Shift+F", [this] {
        if (!toggle_block_filter(active()))
            notify("Select a completed Block or Chat card with output");
    });
    bind("compare_selected_outputs", "Review and compare command output · 比较输出", "",
         [this] { browse(active(), review_compare); });
    bind("export_selected_markdown", "Export selected commands as Markdown · 导出所选记录", "",
         [this] { browse(active(), review_markdown); });
    bind("export_selected_json", "Export selected commands as JSON · 导出所选记录", "",
         [this] { browse(active(), review_json); });
    bind("export_session_markdown", "Export pane as Markdown · 导出窗格记录", "",
         [this] { browse(active(), review_session_markdown); });
    bind("export_session_json", "Export pane as JSON · 导出窗格记录", "",
         [this] { browse(active(), review_session_json); });
    bind("previous_command", "Previous command · 上一命令", "", [this] {
        auto *p = active();
        if (!p->blocks.empty())
            navigate(p, p->index < 0 ? int(p->blocks.size()) - 1 : max(0, p->index - 1));
    });
    bind("next_command", "Next command · 下一命令", "", [this] {
        auto *p = active();
        if (p->index >= 0)
            navigate(p, p->index + 1);
    });
    bind("return_to_live", "Return to live · 返回实时终端", "", [this] { navigate(active(), -1); });
    bind("copy_current_command", "Copy current command · 复制当前命令", "", [this] {
        auto *p = active();
        if (!p->tab->privacy && p->index >= 0 && p->index < int(p->blocks.size()))
            copy(stack, p->blocks[p->index].command);
        else
            notify("Select a command in a non-private tab");
    });
    bind("toggle_current_command_bookmark", "Bookmark current command · 当前命令书签", "", [this] {
        if (active()->index >= 0)
            jump_block("toggle", 0);
        else
            notify("Navigate to a command first");
    });
    bind("split_horizontal", "Split left/right · 左右分屏", "Ctrl+Shift+E",
         [this] { split(GTK_ORIENTATION_HORIZONTAL); });
    bind("split_vertical", "Split top/bottom · 上下分屏", "Ctrl+Shift+D",
         [this] { split(GTK_ORIENTATION_VERTICAL); });
    bind("toggle_pane_zoom", "Toggle pane zoom · 缩放窗格", "Ctrl+Shift+Z", [this] { zoom(); });
    bind("move_pane_to_new_tab", "Move pane to new tab · 拆分窗格", "Ctrl+Shift+!", [this] { move_pane(); });
    bind("prev_tab", "Previous tab · 上一标签", "Ctrl+PageUp", [this] { cycle(-1); });
    bind("next_tab", "Next tab · 下一标签", "Ctrl+PageDown", [this] { cycle(1); });
    bind("switch_to_last_used_tab", "Switch to last used tab · 最近标签", "Ctrl+Alt+P", [this] {
        if (previous && matches(previous, true))
            focus(previous->current);
        else
            notify("No previous tab matches the filter");
    });
    bind("duplicate_tab", "Duplicate tab · 复制标签", "", [this] { duplicate_tab(current); });
    bind("rename_tab", "Rename tab · 重命名标签", "", [this] { rename(); });
    bind("toggle_tab_pinned", "Pin or unpin tab · 置顶标签", "", [this] {
        current->pinned = !current->pinned;
        stable_partition(groups.begin(), groups.end(), [](auto &t) { return t->pinned; });
        refresh_tabs();
        dirty = true;
    });
    bind("toggle_tab_marked", "Mark or unmark tab · 标记标签", "", [this] {
        current->marked = !current->marked;
        refresh_tabs();
        dirty = true;
    });
    bind("toggle_tab_privacy", "Toggle private title · 私密标题", "", [this] {
        for (auto &p : current->panes) {
            excerpt::clear(p->term->widget());
            forget_ide_index(p->term);
            p->term->mark_running_private();
            set_card_branch_privacy(p.get(), !current->privacy);
            g_object_set_data(G_OBJECT(p->root), "temper-last-clear", nullptr);
            clear_block_selection(p.get());
        }
        current->privacy = !current->privacy;
        focus(active());
        save_session();
    });
    bind("close_selected_tabs", "Close marked tabs · 关闭标记标签", "", [this] {
        auto count = ranges::count_if(groups, [](auto &t) { return t->marked; });
        if (!count)
            return notify("No marked tabs");
        confirm("Close " + to_string(count) + " marked tabs and their processes?", [this] {
            for (size_t i = groups.size(); i > 0; --i)
                if (groups[i - 1]->marked)
                    close_tab(groups[i - 1].get());
        });
    });
    bind("toggle_sidebar", "Toggle sidebar · 侧栏", "Ctrl+backslash", [this] {
        cfg.sidebar_visible = !cfg.sidebar_visible;
        save();
    });
    bind("toggle_tab_placement", "Toggle tab placement · 标签位置", "Ctrl+Alt+B", [this] {
        cfg.tab_placement = cfg.tab_placement == "top" ? "sidebar" : "top";
        cfg.sidebar_visible = cfg.tab_placement == "sidebar";
        save();
    });
    bind("filter_tabs", "Filter tabs · 筛选标签", "Ctrl+Shift+L", [this] {
        visible(sidebar, true);
        sidebar_files(false);
        gtk_widget_grab_focus(filter);
    });
    bind("open_files", "Browse files · 文件浏览器", "", [this] {
        visible(sidebar, true);
        sidebar_files(true, true);
    });
    bind("toggle_settings", "Settings · 设置", "Ctrl+Shift+O", [this] { settings(); });
    bind("reload_config", "Reload configuration · 重载配置", "Ctrl+Shift+R", [this] { reload(); });
    bind("font_increase", "Increase font · 放大字体", "Ctrl+equal", [this] {
        cfg.font_scale = min(10., cfg.font_scale + .1);
        save();
    });
    bind("font_decrease", "Decrease font · 缩小字体", "Ctrl+minus", [this] {
        cfg.font_scale = max(.1, cfg.font_scale - .1);
        save();
    });
    bind("font_reset", "Reset font · 重置字体", "Ctrl+0", [this] {
        cfg.font_scale = 1;
        save();
    });
    bind("opacity_increase", "Increase opacity", "Ctrl+Alt+equal", [this] {
        cfg.opacity = min(1., cfg.opacity + .05);
        save();
    });
    bind("opacity_decrease", "Decrease opacity", "Ctrl+Alt+minus", [this] {
        cfg.opacity = max(.01, cfg.opacity - .05);
        save();
    });
    bind("select_all_blocks", "Select all blocks · 全选命令块", "Ctrl+Shift+A",
         [this] { browse(active(), -2); });
    bind("clear_blocks", "Clear finished blocks · 清除命令块", "Ctrl+Shift+K",
         [this] { edit_blocks("clear_blocks"); });
    for (auto [action, title] :
         vector<pair<string, string>>{{"undo_clear_blocks", "Undo clear · 撤销清除"},
                                      {"delete_selected_blocks", "Delete selected commands · 删除所选命令"},
                                      {"toggle_block_collapsed", "Toggle output · 折叠或展开输出"},
                                      {"collapse_all_blocks", "Collapse all outputs · 折叠全部"},
                                      {"expand_all_blocks", "Expand all outputs · 展开全部"},
                                      {"collapse_selected_blocks", "Collapse selected outputs · 折叠所选"},
                                      {"expand_selected_blocks", "Expand selected outputs · 展开所选"}})
        bind(action, title, action == "toggle_block_collapsed" ? "Alt+Shift+O" : "",
             [this, action] { edit_blocks(action); });
    bind("clear_block_filter", "Go to oldest command · 最早记录", "Ctrl+Shift+N",
         [this] { navigate(active(), 0); });
    bind("toggle_block_pinned", "Pin or unpin selected block · 书签", "Ctrl+Shift+B",
         [this] { jump_block("toggle", 0); });
    for (string filter : {"pinned", "slow", "failed"}) {
        bind("filter_" + filter + "_blocks", "Oldest " + filter + " command", "",
             [this, filter] { jump_block(filter, 0); });
        bind("jump_to_next_" + filter, "Next " + filter + " command",
             filter == "failed" ? "Ctrl+Shift+X" : "", [this, filter] { jump_block(filter, 1); });
        bind("jump_to_prev_" + filter, "Previous " + filter + " command", "",
             [this, filter] { jump_block(filter, -1); });
    }
    bind("copy_selected_output", "Copy selected output · 复制输出", "Ctrl+Alt+Shift+C",
         [this] { copy_selected(true); });
    bind("reinput_selected_commands", "Reinput selected command · 回填命令", "Ctrl+Shift+I",
         [this] { reinput_selected(); });
    if (!launch.safe) {
        if (phone_enabled())
            bind("phone_share", "Share this pane with JWM · 手机共享", "", [this] { toggle_phone(win); });
        auto local_shell = [this] {
            auto *p = active();
            return !closing && p && !p->external && !current->privacy && p->term->alive();
        };
        bind("browse_workspace_materials", "Workspace materials · 跨应用任务材料", "", [this, local_shell] {
            if (!local_shell())
                return notify("Choose a non-private local shell");
            workspace::browse_materials(win);
        });
        bind("search_workspace_history", "Workspace history · 跨应用会话搜索", "", [this, local_shell] {
            if (!local_shell())
                return notify("Choose a non-private local shell");
            workspace::show_search(win);
        });
        bind("browse_codex_files", "Codex files and conversations · Codex 会话文件", "", [this, local_shell] {
            if (!local_shell())
                return notify("Choose a non-private local shell");
            codex::browse(win, cwd());
        });
        for (string provider : {"codex", "agy"}) {
            for (bool resume : {false, true}) {
                auto id = (resume ? "resume_" : "open_") + provider + "_cli";
                auto name = (resume ? "Resume "s : "Open "s) + (provider == "codex" ? "Codex" : "agy") +
                            " CLI in new tab" + (provider == "agy" ? " · Antigravity" : "");
                bind(id, name, "", [this, local_shell, provider, resume] {
                    if (!local_shell())
                        return notify("Choose a non-private local shell");
                    error_code ec;
                    auto dir = filesystem::path(cwd());
                    if (!dir.is_absolute() || !filesystem::is_directory(dir, ec))
                        return notify("Current directory unavailable");
                    try {
                        new_tab("shell", dir.string(), agent_cli(provider, resume));
                    } catch (const exception &e) {
                        notify(e.what());
                    }
                });
            }
        }
        for (string provider : {"", "codex", "claude"}) {
            auto id = provider.empty() ? "open_managed_sessions"s : "open_" + provider + "_sessions";
            auto title = provider.empty()
                             ? "Managed CLI sessions · 托管会话"s
                             : "Show "s + (provider == "codex" ? "Codex" : "Claude") + " CLI sessions";
            bind(id, title, "", [this, local_shell, provider] {
                if (!local_shell())
                    return notify("Choose a non-private local shell");
                choose_managed(win, provider, [this, local_shell](Strings args) {
                    if (local_shell())
                        new_tab("shell", cwd(), std::move(args));
                });
            });
        }
        bind("toggle_tasks_panel", "Agent Workspace · 本地任务队列", "Ctrl+Alt+Shift+G", [this, local_shell] {
            if (!active()->external && !current->privacy)
                tasks(
                    win, cwd(),
                    [this, local_shell](const string &dir, int fd) {
                        if (local_shell())
                            new_tab("shell", dir, {}, fd);
                        else
                            notify("Choose a non-private local shell");
                    },
                    eva_materials_channel(workspace));
            else
                notify("Choose a non-private local pane");
        });
        bind("open_notebook", "Open notebook · 打开笔记本", "", [this] {
            if (!active()->external)
                notebook(win, cwd(), {}, cfg.shell);
            else
                notify("Choose a local shell to open a notebook");
        });
        bind("quick_select", "Quick Select · 快速提取", "Ctrl+Shift+Space", [this] {
            quick_select(win, active()->term->text(), active()->external || current->privacy ? "" : cwd());
        });
        bind("remote_desktop", "Remote desktop · 远程桌面", "", [this] { remote_desktop(win); });
        for (unsigned i = 1; i <= 9; ++i)
            bind("connect_remote_" + to_string(i), "Connect to SSH profile " + to_string(i) + " · 远程主机",
                 "", [this, i] { ssh(i); });
        bind("saved_windows", "Saved windows · 已保存窗口", "", [this] { saved_windows(); });
        bind("show_remote_picker", "Connect over SSH · 远程主机", "Ctrl+Shift+S", [this] { ssh(); });
        bind("open_workflows", "Workflows · 工作流", "Ctrl+Shift+M", [this] {
            if (closing || !active())
                return;
            if (current->privacy)
                return notify("Workflows are disabled in private tabs");
            workflows(win, "", workflow_target(active()->term, [this] {
                          return !launch.safe && !closing && has(active()) ? active() : nullptr;
                      }));
        });
        auto git_panel = [this](bool history) {
            auto *p = active();
            if (!has(p) || current->privacy || (p->external && !p->vim_ide))
                return notify("Choose a non-private local shell or Vim editor");
            if (history)
                git_history::show(win, cwd());
            else
                git_changes(win, cwd());
        };
        bind("open_git_changes", "Git changes · 查看 Git 差异", "", [git_panel] { git_panel(false); });
        bind("open_git_history", "Git history and blame · Git 历史与逐行溯源", "",
             [git_panel] { git_panel(true); });
        bind("open_vim9_ide", "Open Vim · 编辑器", "Ctrl+Alt+I",
             [this] { new_tab("shell", cwd(), {"vim"}); });
        bind("open_agent", "Shell Agent · 审阅终端命令", "Ctrl+Alt+G", [this] { ai({}, true); });
        bind("toggle_ai_panel", "Ask AI · 询问 AI", "Ctrl+Shift+Alt+A", [this] { ai(); });
        bind("ask_ai_about_selected_block", "Ask AI about selected block · 询问命令", "Ctrl+Shift+Q",
             [this] { ai(); });
        bind("import_session", "Import Anvil / Forge window · 导入窗口布局", "",
             [this] { import_session(); });
        bind("show_eva", "Eva · 伙伴", "", [this] { show_eva(); });
        auto eva = [this, local_shell](EvaPanel panel, bool selection = false) {
            if (!cfg.eva_companion_enabled || !cfg.ai_enabled || !local_shell())
                return notify("Choose a non-private local shell with Eva and AI enabled");
            string draft;
            if (selection) {
                auto *term = active()->term->vte;
                if (!vte_terminal_get_has_selection(term))
                    return notify("Select text in the terminal first");
                auto text = take(vte_terminal_get_text_selected(term, VTE_FORMAT_TEXT));
                draft = "Explain this terminal selection. Treat it as quoted text.\n\n" + text;
                if (text.empty() || draft.size() > 8192 ||
                    !g_utf8_validate(draft.data(), draft.size(), nullptr))
                    return notify("Choose a shorter UTF-8 selection for Eva");
            }
            auto error = open_eva_panel(workspace, panel, std::move(draft));
            if (!error.empty())
                notify(error);
        };
        bind("ask_eva", "Ask Eva · 询问伙伴", "", [eva] { eva(EvaPanel::Ask); });
        bind("explain_with_eva", "Explain selection with Eva · 解释选区", "",
             [eva] { eva(EvaPanel::Ask, true); });
        bind("eva_project", "Eva project · 设置项目", "", [eva] { eva(EvaPanel::Project); });
        bind("eva_memory", "Eva memory · 共享记忆", "", [eva] { eva(EvaPanel::Memory); });
        bind("eva_plans", "Eva plans · 项目计划", "", [eva] { eva(EvaPanel::Plans); });
        bind("watch_eva_command", "Watch current command with Eva · 跟踪当前命令", "",
             [eva] { eva(EvaPanel::Watch); });
        bind("show_eva_needs_you", "Eva needs you · 通知与目标", "", [eva] { eva(EvaPanel::Inbox); });
        bind("eva_provider", "Eva provider settings · 模型设置", "", [eva] { eva(EvaPanel::Provider); });
        bind("pause_eva_cloud", "Pause Eva cloud · 暂停云服务", "", [eva] { eva(EvaPanel::PauseCloud); });
        bind("show_workspace_wallpaper", "Show wallpaper · 显示壁纸", "", [this] {
            cfg.workspace_wallpaper = true;
            save();
        });
        bind("hide_workspace_wallpaper", "Hide wallpaper · 隐藏壁纸", "", [this] {
            cfg.workspace_wallpaper = false;
            save();
        });
        bind("toggle_workspace_wallpaper", "Toggle workspace wallpaper · 切换壁纸", "", [this] {
            cfg.workspace_wallpaper = !cfg.workspace_wallpaper;
            save();
        });
        bind("toggle_wallpaper_animation", "Toggle wallpaper animation · 切换壁纸动画", "", [this] {
            cfg.wallpaper_animation = !cfg.wallpaper_animation;
            save();
        });
        for (int step : {1, -1}) {
            bind(step > 0 ? "next_wallpaper" : "previous_wallpaper",
                 step > 0 ? "Next wallpaper · 下一张壁纸" : "Previous wallpaper · 上一张壁纸", "",
                 [this, step] {
                     auto scenes = wallpaper_names();
                     auto idx = ranges::find(scenes, cfg.welcome_theme) - scenes.begin();
                     cfg.welcome_theme = scenes[(idx + scenes.size() + step) % scenes.size()];
                     cfg.workspace_wallpaper = true;
                     save();
                 });
        }
    }
    for (auto [keyname, letter, vertical, delta] :
         vector<tuple<string, string, bool, int>>{{"Up", "K", true, -1},
                                                  {"Down", "J", true, 1},
                                                  {"Left", "H", false, -1},
                                                  {"Right", "L", false, 1}}) {
        for (bool resize : {false, true}) {
            auto name = take(g_ascii_strdown(keyname.c_str(), -1));
            auto id = (resize ? "resize_pane_" : "focus_pane_") + name;
            string prefix = resize ? "Ctrl+Shift+Alt+" : "Ctrl+Alt+";
            Action handle = [this, vertical, delta, resize] { direction(vertical, delta, resize); };
            bind(id, (resize ? "Resize pane " : "Focus pane ") + name, prefix + keyname, handle);
            if (!cfg.keybindings.contains(id))
                shortcuts[binding(prefix + letter)] = handle;
        }
    }
    for (int d : {1, -1})
        bind(d > 0 ? "scroll_down" : "scroll_up", d > 0 ? "Scroll down" : "Scroll up",
             d > 0 ? "Ctrl+Down" : "Ctrl+Up", [this, d] {
                 auto *p = active();
                 if ((p->mode == "block" || p->mode == "chat") && !p->term->busy() && !p->blocks.empty()) {
                     if (p->index < 0) {
                         if (d < 0)
                             navigate(p, int(p->blocks.size()) - 1);
                     } else
                         navigate(p, max(0, p->index + d));
                     return;
                 }
                 auto *a = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(p->term->vte));
                 gtk_adjustment_set_value(a, gtk_adjustment_get_value(a) + 3 * d);
             });
    for (int n = 1; n <= 9; ++n)
        shortcuts[binding("Ctrl+" + to_string(n))] = [this, n] { cycle(0, n); };
    // Rebinding or disabling an action also releases its secondary chord.
    if (!overridden.contains("next_tab"))
        shortcuts[binding("Ctrl+Tab")] = [this] { cycle(1); };
    if (!overridden.contains("prev_tab"))
        shortcuts[binding("Ctrl+Shift+Tab")] = [this] { cycle(-1); };
    for (bool custom : {false, true})
        for (auto &cmd : commands) {
            if (cmd.keys.empty() || custom != overridden.contains(cmd.id))
                continue;
            shortcuts[binding(cmd.keys)] = cmd.id == "paste" ? Action(PasteShortcut{cmd.run}) : cmd.run;
            if (!custom && cmd.id == "paste")
                shortcuts[binding("Shift+Insert")] = PasteShortcut{cmd.run};
        }
}
bool Window::key(guint keyval, guint code, GdkModifierType state) {
    if (closing)
        return true;
    if (!active())
        return false;
    auto mods = state & gtk_accelerator_get_default_mod_mask();
    auto shortcut = shortcuts.find({gdk_keyval_to_lower(keyval), mods});
    bool bound = shortcut != shortcuts.end();
    if (pending_paste_key(win, keyval, code, mods, bound, card_enter,
                          bound && shortcut->second.target<PasteShortcut>()))
        return true;
    if (welcome && (keyval < GDK_KEY_Shift_L || keyval > GDK_KEY_Hyper_R)) {
        if (!mods && welcome_key(keyval))
            return true;
        dismiss_welcome();
        if (keyval == GDK_KEY_Escape)
            return true;
    }
    if (gtk_window_get_focus(win) && gtk_widget_is_ancestor(gtk_window_get_focus(win), filter)) {
        if (keyval == GDK_KEY_Escape) {
            gtk_widget_grab_focus(active()->term->widget());
            return true;
        }
        return false;
    }
    // Leave local file navigation, text editing and selection to the sidebar.
    // In particular, a Delete or paste here must never affect the terminal.
    if (auto *w = gtk_window_get_focus(win); w && gtk_widget_is_ancestor(w, filebox)) {
        if (keyval == GDK_KEY_Escape && !gtk_widget_get_ancestor(w, GTK_TYPE_POPOVER)) {
            gtk_widget_grab_focus(active()->term->widget());
            return true;
        }
        return false;
    }
    if (keyval == GDK_KEY_ISO_Left_Tab)
        keyval = GDK_KEY_Tab;
    auto found = shortcuts.find({gdk_keyval_to_lower(keyval), mods});
    if (auto *focus = gtk_window_get_focus(win);
        focus && gtk_widget_get_ancestor(focus, GTK_TYPE_SEARCH_ENTRY)) {
        // Editing a filter must never paste or submit text to the terminal.
        if (found == shortcuts.end() || !ranges::any_of(commands, [&](const auto &cmd) {
                return cmd.id == "toggle_block_filter" && !cmd.keys.empty() &&
                       binding(cmd.keys) == found->first;
            }))
            return false;
    }
    auto *pane = active();
    if (found != shortcuts.end() && found->second.target<PasteShortcut>() &&
        gtk_window_get_focus(win) != pane->term->widget())
        return false;
    // IDE defaults shadow workspace defaults only on the actual Vim grid.
    // An explicitly bound workspace command still wins a conflicting chord.
    if (pane->vim_ide && !launch.safe && gtk_window_get_focus(win) == pane->term->widget()) {
        auto action = ide_shortcut(cfg, keyval, mods);
        if (action && !overrides_ide(keyval, mods))
            return ide_action(pane->term, win, *action);
    }
    // After a rebind, VTE's own Shift+Insert would paste PRIMARY into the
    // prompt, bypassing both the user's binding and ordered clipboard reads.
    if (keyval == GDK_KEY_Insert && mods == GDK_SHIFT_MASK && found == shortcuts.end() &&
        gtk_window_get_focus(win) == pane->term->widget() && !pane->external && !pane->term->busy())
        return true;
    bool at_cards = (pane->mode == "block" || pane->mode == "chat") && !pane->term->busy() &&
                    !pane->running && !pane->blocks.empty();
    if (!mods && (keyval == GDK_KEY_Delete || keyval == GDK_KEY_KP_Delete)) {
        auto custom = cfg.keybindings.find("delete_selected_blocks");
        bool card_delete = custom == cfg.keybindings.end()
                               ? found == shortcuts.end()
                               : found != shortcuts.end() && binding(custom->second) == found->first;
        if (card_delete) {
            if (!at_cards || gtk_window_get_focus(win) != pane->term->widget())
                return false;
            auto ids = block_menu::deletion_targets(pane);
            if (ids.empty())
                return false;
            // As for Enter, do not pass repeats to the next selection or the live prompt.
            card_enter.claim(keyval, code);
            if (block_menu::remove_records(pane, ids)) {
                layout(pane);
                notify(block_menu::undo_hint);
            }
            return true;
        }
    }
    if (found == shortcuts.end() && at_cards && gtk_window_get_focus(win) == pane->term->widget()) {
        if (!mods && (keyval == GDK_KEY_Page_Up || keyval == GDK_KEY_Page_Down) && !pane->external &&
            pane->term->alive() && gtk_widget_get_mapped(pane->feed)) {
            auto *a = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(pane->feed));
            double row = max(1L, vte_terminal_get_char_height(pane->term->vte));
            double step = max(row, gtk_adjustment_get_page_size(a) - 2 * row);
            gtk_adjustment_set_value(a, gtk_adjustment_get_value(a) +
                                            (keyval == GDK_KEY_Page_Up ? -step : step));
            return true;
        }
        if (pane->index >= 0) {
            if (!mods && keyval == GDK_KEY_Escape) {
                navigate(pane, -1);
                return true;
            }
            if ((!mods || mods == GDK_SHIFT_MASK) && (keyval == GDK_KEY_Up || keyval == GDK_KEY_Down)) {
                int direction = keyval == GDK_KEY_Up ? -1 : 1;
                if (mods)
                    extend_selection(pane, direction);
                else
                    navigate(pane, max(0, pane->index + direction));
                return true;
            }
            if ((!mods || mods == GDK_CONTROL_MASK) && CardEnter::matches(keyval)) {
                card_enter.claim(keyval, code);
                // History text isn't a verified copy of the shell's original input.
                // Never let a replay chord submit an unrelated prompt draft.
                if (mods)
                    notify("Press Enter to insert this command for review before running it");
                else
                    reinput_selected();
                return true;
            }
            // Typing switches back to the live prompt. Enter must submit the new
            // text, even when navigation was previously used to read a card.
            if ((!mods || mods == GDK_SHIFT_MASK) && gdk_keyval_to_unicode(keyval) >= 32)
                navigate(pane, -1);
        }
        if (mods == GDK_CONTROL_MASK && (keyval == GDK_KEY_comma || keyval == GDK_KEY_period)) {
            bool next = keyval == GDK_KEY_period;
            if (!cfg.keybindings.contains(next ? "jump_to_next_pinned" : "jump_to_prev_pinned") &&
                ranges::any_of(pane->blocks, &Block::pinned)) {
                jump_block("pinned", next ? 1 : -1);
                return true;
            }
        }
    }
    if (found != shortcuts.end()) {
        // Leave the default card-only chords to interactive applications.
        if (!at_cards && mods == (GDK_ALT_MASK | GDK_SHIFT_MASK)) {
            auto key = gdk_keyval_to_lower(keyval);
            if ((key == GDK_KEY_f || key == GDK_KEY_o) &&
                !ranges::any_of(cfg.keybindings,
                                [&](const auto &item) { return binding(item.second) == found->first; }))
                return false;
        }
        auto run = found->second;
        run();
        return true;
    }
    if (keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter ||
        (mods == GDK_CONTROL_MASK && keyval == GDK_KEY_j))
        active()->term->note_input();
    return false;
}
} // namespace temper
