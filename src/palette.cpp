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
    std::optional<std::vector<Block>> history;
    std::vector<Hit> hits;
    std::function<bool()> valid_source;
    std::function<void()> populate;
    bool alt_d = true, copy_key = true;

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
        if (!valid_source())
            return message("Source unavailable or private");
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
        // Destroying the dialog also frees this picker.
        auto action = hits[index].run;
        gtk_window_destroy(dialog);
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

    void render() {
        gtk_list_box_remove_all(GTK_LIST_BOX(list));
        hits.clear();
        message("↑ ↓   Select      Enter   Open      Esc   Cancel");
        visible(copy_controls, false);
        populate();
        std::stable_sort(hits.begin(), hits.end(), [](auto &x, auto &y) { return x.score > y.score; });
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
        select(0);
        gtk_adjustment_set_value(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroller)), 0);
    }
};
} // namespace

void Window::palette(std::string query) {
    if (!active())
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
    add(p->copy_controls, button("Copy command", [p] { p->copy_record(false); }));
    add(p->copy_controls, button("Directory", [p] { p->copy_record(true); }, "Copy directory · Alt+D"));
    p->alt_d = !shortcuts.contains({GDK_KEY_d, GDK_ALT_MASK});
    p->copy_key = !cfg.keybindings.contains("copy");

    const auto now = g_get_real_time() / 1000;
    std::weak_ptr<Terminal> source = active()->term;
    auto valid = [this, source] {
        auto original = source.lock();
        return original && !closing && active() && active()->term == original;
    };
    p->valid_source = [this, valid] { return valid() && !current->privacy && !launch.safe; };
    auto paste = [this, source, valid](string cmd) {
        if (!valid() || current->privacy || launch.safe || !safe_history_text(cmd)) {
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
    p->populate = [this, p, now, valid, paste, insert] {
        if (!valid())
            return p->message("Source pane is no longer active");
        string input = gtk_editable_get_text(GTK_EDITABLE(p->entry));
        input.erase(0, input.find_first_not_of(" \t"));
        auto &rows = p->hits;
        if (input.starts_with('@')) {
            if (!p->valid_source() || !cfg.command_history_enabled)
                return p->message("History unavailable in this pane");
            if (input.size() > 65530)
                return p->message("History query too long");
            if (!p->history)
                p->history = History(cfg.command_history_path).load(10000);
            for (auto &block : *p->history) {
                if (!match_history(block, input, now))
                    continue;
                string detail = block.status < 0 ? "Unknown" : "Exit " + std::to_string(block.status);
                if (!block.cwd.empty())
                    detail += "   ·   " + block.cwd;
                rows.push_back({block.command, detail, relative_age(block.end_ms, now),
                                [paste, text = block.command] { paste(text); }, &block});
                if (rows.size() >= 120)
                    break;
            }
            visible(p->copy_controls, !rows.empty());
            p->message("Enter   Insert for editing");
            return;
        }
        if (input.starts_with(':') || input.starts_with('?')) {
            if (!p->valid_source())
                return p->message("Unavailable in this pane");
            auto text = input.substr(1);
            if (input[0] == ':') {
                rows.push_back({"Browse workflows · 工作流", text, "Enter",
                                [this, text, insert] { workflows(win, text, insert); }});
            } else if (cfg.ai_enabled) {
                rows.push_back({"Ask AI · 询问 AI", text, "Enter", [this, text] { ai(text); }});
            } else
                p->message("AI is disabled");
            return;
        }
        if (input.starts_with('>'))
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
            auto run = cmd.run;
            if (cmd.id == "open_workflows") {
                // The source can disappear between rendering and activation.
                run = [this, valid, run] {
                    if (valid())
                        run();
                    else if (!closing)
                        notify("The original terminal is no longer available or active.");
                };
            }
            rows.push_back({cmd.title, {}, cmd.keys, std::move(run), nullptr, score});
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
    connect(p->entry, "changed", [p] { p->render(); });
    p->render();
    gtk_window_present(p->dialog);
    gtk_widget_grab_focus(p->entry);
    gtk_editable_set_position(GTK_EDITABLE(p->entry), -1);
}
} // namespace temper
