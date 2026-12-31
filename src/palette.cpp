#include "file_access.hpp"
#include "history_page.hpp"
#include "wallpaper.hpp"
#include "window.hpp"
#include "workflows.hpp"

#include <algorithm>
#include <optional>

namespace temper {
namespace {
using namespace ui;
using std::string;
using std::string_view;

struct Hit {
    string title, detail, key;
    Action run;
    const Block *block = nullptr;
    int score = 0;
    enum Group { Command, WorkflowRow, HistoryRow } group = Command;
};

// Fold code points, never individual bytes of a Chinese character. Ignore both
// ordinary spaces and the full-width spaces produced by some input methods.
string fold(const string &query) {
    const auto lowered = take(g_utf8_casefold(query.c_str(), -1));
    string result;
    for (auto *p = lowered.c_str(); *p; p = g_utf8_next_char(p)) {
        auto c = g_utf8_get_char(p);
        if (g_unichar_isspace(c))
            continue;
        if (c == 0xff1a)
            result += ':';
        else
            result.append(p, g_utf8_next_char(p) - p);
    }
    return result;
}

int rank(const string &query, const string &name) {
    if (query.empty())
        return 1;
    const auto word = fold(name);
    if (word == query)
        return 5;
    if (word.starts_with(query))
        return 4;
    if (word.find(query) != string::npos)
        return 3;
    auto *q = query.c_str();
    for (auto *p = word.c_str(); *p; p = g_utf8_next_char(p)) {
        if (g_utf8_get_char(p) == g_utf8_get_char(q)) {
            q = g_utf8_next_char(q);
            if (!*q)
                return 1;
        }
    }
    return 0;
}

string wallpaper_action(string_view key) {
    if (key == "show")
        return "show_workspace_wallpaper";
    if (key == "hide")
        return "hide_workspace_wallpaper";
    if (key == "next")
        return "next_wallpaper";
    if (key == "previous")
        return "previous_wallpaper";
    if (key == "motion")
        return "toggle_wallpaper_animation";
    if (key == "toggle")
        return "toggle_workspace_wallpaper";
    return {};
}

struct Picker {
    GtkWindow *dialog{};
    GtkWidget *entry{}, *list{}, *scroller{}, *hint{}, *copy_controls{};
    std::optional<HistoryPage> history;
    std::optional<WorkflowLibrary> library;
    bool reading_workflows = false, mixed = false, workflow_query = false;
    GtkWidget *newer{}, *older{};
    bool loading = false, browsing = false;
    std::vector<Hit> hits;
    std::function<bool()> valid_source, history_allowed;
    std::function<void()> populate;
    bool alt_d = true, copy_key = true;

    // Workflows are read once per open palette, without blocking the UI.
    // Keep actions ahead of workflows and only append history once the
    // workflow tier is ready, so late results never change the selected row.
    bool workflows_ready() {
        if (library)
            return true;
        message("Reading workflows…");
        if (!reading_workflows) {
            reading_workflows = true;
            local::background<WorkflowLibrary>(
                GTK_WIDGET(dialog),
                [] {
                    try {
                        return discover_workflows();
                    } catch (const std::exception &) {
                        return WorkflowLibrary{{}, 1, "Cannot read workflow library"};
                    }
                },
                [this](WorkflowLibrary result) {
                    library = std::move(result);
                    if (mixed || workflow_query)
                        refresh();
                });
        }
        return false;
    }
    void refresh() {
        auto *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(list));
        render(row ? gtk_list_box_row_get_index(row) : 0);
    }
    void append_workflows(const string &query, GtkWindow *parent, const WorkflowInsert &insert) {
        std::vector<Hit> matches;
        auto term = fold(query);
        for (const auto &item : library->entries) {
            int score = rank(term, item.name);
            if (!score && !workflow_matches(item, query))
                continue;
            auto detail = item.description.empty() ? item.command : item.description;
            string tags;
            for (const auto &tag : item.tags) {
                if (!tags.empty())
                    tags += ", ";
                tags += tag;
            }
            if (!tags.empty())
                detail = tags + "   ·   " + detail;
            auto open = [parent, item, insert] {
                // Like history, a zero-argument workflow only fills the line.
                // Keep a form available when the shell cannot take the paste.
                if (item.args.empty()) {
                    try {
                        if (!insert(render_workflow(item, {})))
                            return;
                    } catch (const std::exception &) {
                        // Show the same template diagnostic in the editor.
                    }
                }
                workflow_form(parent, item, insert);
            };
            matches.push_back({item.name, std::move(detail),
                               item.args.empty() ? "Workflow · Insert" : "Workflow · Preview",
                               std::move(open), nullptr, score, Hit::WorkflowRow});
        }
        std::stable_sort(matches.begin(), matches.end(),
                         [](const Hit &a, const Hit &b) { return a.score > b.score; });
        size_t limit = workflow_query ? 120 : 24;
        for (size_t i = 0; i < std::min(limit, matches.size()); ++i)
            hits.push_back(std::move(matches[i]));
        if (workflow_query) {
            hits.push_back({"Browse workflows · 工作流", query, "Library",
                            [parent, query, insert] { workflows(parent, query, insert); }, nullptr, -1,
                            Hit::WorkflowRow});
            string notice = std::to_string(matches.size()) + " workflows";
            if (matches.size() > limit)
                notice += "   ·   Refine to see more";
            if (library->skipped)
                notice += "   ·   " + std::to_string(library->skipped) + " skipped";
            message(notice + "   ·   Enter to insert or fill arguments");
        }
    }

    void load_history(const std::vector<Block> &blocks, const string &path) {
        history.emplace(blocks);
        if (path.empty())
            return;
        struct Read {
            GWeakRef dialog{};
            string path;
            std::vector<Block> rows;
            ~Read() { g_weak_ref_clear(&dialog); }
        };
        loading = true;
        auto *job = new Read;
        g_weak_ref_init(&job->dialog, dialog);
        job->path = path;
        g_autoptr(GTask) task = g_task_new(
            nullptr, nullptr,
            [](GObject *, GAsyncResult *result, gpointer) {
                auto *job = static_cast<Read *>(g_task_get_task_data(G_TASK(result)));
                g_autoptr(GtkWindow) win = GTK_WINDOW(g_weak_ref_get(&job->dialog));
                if (!win || !gtk_widget_get_realized(GTK_WIDGET(win)))
                    return;
                auto *picker = static_cast<Picker *>(g_object_get_data(G_OBJECT(win), "temper-picker"));
                if (!picker)
                    return;
                picker->loading = false;
                if (!picker->history_allowed()) {
                    if (picker->browsing || picker->mixed)
                        picker->render();
                    return;
                }
                picker->history->append(std::move(job->rows));
                if (picker->browsing || picker->mixed)
                    picker->refresh();
            },
            nullptr);
        g_task_set_task_data(task, job, [](gpointer data) { delete static_cast<Read *>(data); });
        g_task_run_in_thread(task, [](GTask *task, gpointer, gpointer data, GCancellable *) {
            auto *job = static_cast<Read *>(data);
            job->rows = History(job->path).load(10000);
            g_task_return_boolean(task, true);
        });
    }
    void change_page(bool forward) {
        if (!browsing)
            return;
        if (!history_allowed() || (history && history->move(forward)))
            render();
    }
    const Hit *selected() const {
        auto *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(list));
        if (!row)
            return nullptr;
        const auto index = size_t(gtk_list_box_row_get_index(row));
        return index < hits.size() ? &hits[index] : nullptr;
    }

    void message(const string &text) { gtk_label_set_text(GTK_LABEL(hint), text.c_str()); }

    void copy_record(bool directory) {
        const auto *hit = selected();
        if (!hit || !hit->block)
            return;
        if (!history_allowed())
            return render();
        auto &text = directory ? hit->block->cwd : hit->block->command;
        if (!safe_history_text(text) || (directory && !g_path_is_absolute(text.c_str())))
            return message("No usable directory for this command");
        copy(entry, text);
        message(directory ? "Directory copied" : "Command copied");
    }

    void accept(GtkListBoxRow *row) {
        if (!row)
            return;
        const size_t index = gtk_list_box_row_get_index(row);
        if (index >= hits.size() || !hits[index].run)
            return;
        // A shell can exit while the palette is open. Never redirect an
        // already rendered action to the pane that replaced it.
        auto allowed = hits[index].block ? history_allowed : valid_source;
        if (!allowed())
            return render();
        // Destroying the dialog frees this picker and may move focus.
        auto action = hits[index].run;
        gtk_window_destroy(dialog);
        if (allowed())
            action();
    }

    void select(int index) {
        if (hits.empty())
            return;
        index = std::clamp(index, 0, int(hits.size()) - 1);
        auto *target = gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), index);
        gtk_list_box_select_row(GTK_LIST_BOX(list), target);
        auto *adjustment = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroller));
        graphene_rect_t area;
        if (gtk_widget_compute_bounds(GTK_WIDGET(target), list, &area))
            gtk_adjustment_clamp_page(adjustment, area.origin.y, area.origin.y + area.size.height);
    }

    gboolean key(guint key, GdkModifierType state) {
        const auto mods = state & gtk_accelerator_get_default_mod_mask();
        if (browsing && mods == GDK_ALT_MASK && (key == GDK_KEY_Page_Up || key == GDK_KEY_Page_Down)) {
            change_page(key == GDK_KEY_Page_Down);
            return true;
        }
        if (mods == GDK_ALT_MASK && key == GDK_KEY_d && alt_d) {
            copy_record(true);
            return true;
        }
        if (mods == (GDK_CONTROL_MASK | GDK_SHIFT_MASK) && gdk_keyval_to_lower(key) == GDK_KEY_c &&
            copy_key) {
            copy_record(false);
            return true;
        }
        auto *r = gtk_list_box_get_selected_row(GTK_LIST_BOX(list));
        int index = r ? gtk_list_box_row_get_index(r) : 0;
        if ((!mods && key == GDK_KEY_Up) || (mods == GDK_CONTROL_MASK && key == GDK_KEY_p))
            select(index - 1);
        else if ((!mods && key == GDK_KEY_Down) || (mods == GDK_CONTROL_MASK && key == GDK_KEY_n))
            select(index + 1);
        else if (!mods && key == GDK_KEY_Page_Up)
            select(index - 7);
        else if (!mods && key == GDK_KEY_Page_Down)
            select(index + 7);
        else if (mods == GDK_CONTROL_MASK && key == GDK_KEY_Home)
            select(0);
        else if (mods == GDK_CONTROL_MASK && key == GDK_KEY_End)
            select(int(hits.size()) - 1);
        else
            return false;
        return true;
    }

    void render(int selected_index = 0) {
        browsing = mixed = workflow_query = false;
        gtk_list_box_remove_all(GTK_LIST_BOX(list));
        hits.clear();
        message("↑ ↓   Select      Enter   Open      Esc   Cancel");
        visible(copy_controls, false);
        populate();
        std::stable_sort(hits.begin(), hits.end(), [](auto &x, auto &y) {
            return x.group != y.group ? x.group < y.group : x.score > y.score;
        });
        for (auto &result : hits) {
            auto *item = pad(row(10), 8);
            auto *title = add(item, expand(column(3)));
            add(title, label(result.title));
            if (!result.detail.empty())
                add(title, label(result.detail, "muted"));
            if (!result.key.empty())
                add(item, label(result.key, "caption"));
            gtk_list_box_append(GTK_LIST_BOX(list), item);
        }
        if (hits.empty()) {
            gtk_list_box_append(GTK_LIST_BOX(list), pad(label("No matches", "muted"), 16));
            auto *empty = gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), 0);
            gtk_list_box_row_set_selectable(empty, false);
            gtk_list_box_row_set_activatable(empty, false);
        }
        select(selected_index);
        if (!selected_index)
            gtk_adjustment_set_value(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroller)), 0);
    }
};
} // namespace

void Window::palette(std::string query) {
    auto *pane = active();
    if (!has(pane))
        return;
    auto *p = new Picker;
    auto *box = pad(column(10), 14);
    p->dialog = dialog(win, "Command palette", 650, 500, box);
    g_object_set_data_full(G_OBJECT(p->dialog), "temper-picker", p,
                           [](gpointer data) { delete static_cast<Picker *>(data); });
    p->entry = add(box, gtk_entry_new());
    gtk_entry_set_placeholder_text(GTK_ENTRY(p->entry), "Actions    @ History    : Workflows    ? Ask AI");
    p->list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(p->list), GTK_SELECTION_SINGLE);
    gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(p->list), true);
    p->scroller = add(box, scroll(p->list));
    auto *foot = add(box, row());
    p->hint = add(foot, expand(label("", "muted")));
    p->copy_controls = add(foot, row());
    p->newer = add(p->copy_controls, icon("go-previous-symbolic", "Newer matches · Alt+Page Up",
                                          [p] { p->change_page(false); }));
    p->older = add(p->copy_controls,
                   icon("go-next-symbolic", "Older matches · Alt+Page Down", [p] { p->change_page(true); }));
    add(p->copy_controls, button("Copy command", [p] { p->copy_record(false); }));
    add(p->copy_controls, button("Directory", [p] { p->copy_record(true); }, "Copy directory · Alt+D"));
    p->alt_d = !shortcuts.contains({GDK_KEY_d, GDK_ALT_MASK});
    p->copy_key = !cfg.keybindings.contains("copy");

    const auto now = g_get_real_time() / 1000;
    std::weak_ptr<Terminal> source = pane->term;
    auto valid = [this, pane, source, privacy = pane->tab->privacy] {
        auto original = source.lock();
        return original && has(pane) && active() == pane && pane->term == original &&
               pane->tab->privacy == privacy;
    };
    p->valid_source = valid;
    p->history_allowed = [this, valid] {
        return valid() && !current->privacy && !launch.safe && cfg.command_history_enabled;
    };
    auto paste = [this, source, allowed = p->history_allowed](string cmd) {
        if (!allowed() || !safe_history_text(cmd)) {
            notify("Cannot insert this command here");
            return;
        }
        auto terminal = source.lock();
        if (!terminal->alive() || terminal->busy() || active()->external) {
            notify("Return to an idle local shell to insert the command");
            return;
        }
        gtk_widget_grab_focus(terminal->widget());
        terminal->paste(cmd);
    };

    auto insert = workflow_target(
        source, [this] { return !launch.safe && !closing && has(active()) ? active() : nullptr; });
    p->populate = [this, p, now, paste, insert] {
        if (!p->valid_source())
            return p->message("Source pane is no longer active");
        string input = gtk_editable_get_text(GTK_EDITABLE(p->entry));
        input.erase(0, input.find_first_not_of(" \t"));
        auto &rows = p->hits;
        auto append_history = [&](const string &query) {
            if (!p->history)
                p->load_history(active()->blocks, cfg.command_history_path);
            auto &history = *p->history;
            for (auto *match : history.matches(query, now)) {
                if (p->mixed && rows.size() >= HistoryPage::page_size)
                    break;
                const auto &block = *match;
                string detail = block.status < 0 ? "Unknown" : "Exit " + std::to_string(block.status);
                if (!block.cwd.empty())
                    detail += "   ·   " + block.cwd;
                if (p->mixed)
                    detail = "History   ·   " + detail;
                rows.push_back({block.command, detail, relative_age(block.end_ms, now),
                                [paste, text = block.command] { paste(text); }, &block, 0, Hit::HistoryRow});
            }
        };
        if (input.starts_with('@')) {
            if (!p->history_allowed())
                return p->message("History unavailable in this pane");
            if (input.size() > 65530)
                return p->message("History query too long");
            p->browsing = true;
            append_history(input);
            auto &history = *p->history;
            gtk_widget_set_sensitive(p->newer, history.number() > 1);
            gtk_widget_set_sensitive(p->older, history.has_older());
            visible(p->copy_controls, !rows.empty());
            p->message("Page " + std::to_string(history.number()) +
                       (p->loading ? "   ·   Reading history…" : "   ·   Enter to insert"));
            return;
        }
        if (input.starts_with(':') || input.starts_with('?')) {
            if (current->privacy || launch.safe)
                return p->message("Unavailable in this pane");
            auto text = input.substr(1);
            if (input[0] == ':') {
                if (active()->external)
                    return p->message("Choose a local shell for workflows");
                p->workflow_query = true;
                if (p->workflows_ready())
                    p->append_workflows(text, win, insert);
            } else if (cfg.ai_enabled) {
                rows.push_back({"Ask AI · 询问 AI", text, "Enter", [this, text] { ai(text); }});
            } else
                p->message("AI is disabled");
            return;
        }
        bool commands_only = input.starts_with('>');
        if (commands_only)
            input.erase(0, 1);
        string term = fold(input);
        bool scene = false;
        for (string_view prefix : {"wallpaper:", "壁纸:"}) {
            if (!term.starts_with(prefix))
                continue;
            term.erase(0, prefix.size());
            scene = true;
            break;
        }
        auto action = scene ? wallpaper_action(term) : string{};
        for (auto &cmd : commands) {
            if (launch.safe && cmd.id.find("wallpaper") != string::npos)
                continue;
            if (scene && (action.empty() || cmd.id != action))
                continue;
            int score = scene ? 5 : std::max(rank(term, cmd.title), rank(term, cmd.id));
            if (!score)
                continue;
            rows.push_back({cmd.title, {}, cmd.keys, cmd.run, nullptr, score});
        }
        if (launch.safe || !action.empty())
            return;
        for (auto &name : wallpaper_names()) {
            if (!wallpaper_matches(name, term))
                continue;
            rows.push_back({wallpaper_title(name),
                            {},
                            name == cfg.welcome_theme ? "Current" : "Wallpaper",
                            [this, name] {
                                cfg.welcome_theme = name;
                                cfg.workspace_wallpaper = true;
                                save();
                            },
                            nullptr,
                            term.empty() ? 0 : 4});
        }
        if (scene || commands_only || term.empty() || current->privacy || active()->external ||
            input.size() > 65525)
            return;
        p->mixed = true;
        if (p->history_allowed() && !p->history)
            p->load_history(active()->blocks, cfg.command_history_path);
        if (!p->workflows_ready())
            return;
        p->append_workflows(input, win, insert);
        if (p->history_allowed() && rows.size() < HistoryPage::page_size)
            append_history("@ -- " + input);
        p->message("Enter   Open or insert      : Workflows      @ History      > Actions");
    };
    g_signal_connect(p->list, "row-activated",
                     G_CALLBACK(+[](GtkListBox *, GtkListBoxRow *r, Picker *p) { p->accept(r); }), p);
    connect(p->entry, "activate", [p] { p->accept(gtk_list_box_get_selected_row(GTK_LIST_BOX(p->list))); });
    auto *keys = gtk_event_controller_key_new();
    g_signal_connect(keys, "key-pressed",
                     G_CALLBACK(+[](GtkEventControllerKey *, guint key, guint, GdkModifierType mods,
                                    Picker *p) { return p->key(key, mods); }),
                     p);
    gtk_widget_add_controller(GTK_WIDGET(p->dialog), keys);
    gtk_editable_set_text(GTK_EDITABLE(p->entry), query.c_str());
    connect(p->entry, "changed", [p] {
        if (p->history)
            p->history->reset();
        p->render();
    });
    p->render();
    gtk_window_present(p->dialog);
    gtk_widget_grab_focus(p->entry);
    gtk_editable_set_position(GTK_EDITABLE(p->entry), -1);
}
} // namespace temper
