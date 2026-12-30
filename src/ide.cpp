#include "ide.hpp"
#include "ide_build.hpp"
#include "project_search.hpp"
#include "ui.hpp"
#include "vim_git_ui.hpp"
#include "vim_view.hpp"
#include <memory>

namespace temper {
static void open_build(const std::shared_ptr<Terminal> &term, GtkWindow *parent);
namespace {
using namespace std;
using namespace ui;

using project_search::Match;
function<void(vim::LanguageReply)> feedback(const shared_ptr<Terminal> &term);
void jump(const shared_ptr<Terminal> &term, IdeAction action, vim::Position target);

bool open_at(const shared_ptr<Terminal> &term, vim::Position origin, const Match &file) {
    if (!term || !origin.ticket || !gtk_widget_get_mapped(term->widget()) ||
        !vim::same_context(term->vte, origin.ticket))
        return false;
    gtk_widget_grab_focus(term->widget());
    vim::Position target{file.line, file.column, origin.ticket};
    if (file.path.empty()) {
        if (file.line < 1 || file.column < 1)
            return false;
        jump(term, IdeAction::GoTo, target);
    } else
        vim::open_file(term->vte, target, file.path, feedback(term));
    return true;
}

void choose_file(const shared_ptr<Terminal> &term, GtkWindow *parent, vim::Position origin) {
    struct Choice {
        weak_ptr<Terminal> terminal;
        vim::Position origin;
    };
    g_autoptr(GtkFileDialog) dialog = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dialog, "Open in Vim");
    gtk_file_dialog_open(
        dialog, parent, nullptr,
        [](GObject *source, GAsyncResult *res, gpointer data) {
            unique_ptr<Choice> choice(static_cast<Choice *>(data));
            g_autoptr(GError) error = nullptr;
            g_autoptr(GFile) file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), res, &error);
            auto t = choice->terminal.lock();
            if (!t || !gtk_widget_get_mapped(t->widget()))
                return;
            if (!file) {
                if (g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_FAILED))
                    feedback(t)({"error"});
                return;
            }
            g_autofree char *path = g_file_is_native(file) ? g_file_get_path(file) : nullptr;
            if (!path)
                feedback(t)({"invalid"});
            else if (!open_at(t, choice->origin, {path, 0, {}}))
                feedback(t)({"changed"});
        },
        new Choice{term, origin});
}

void goto_line(const shared_ptr<Terminal> &term, GtkWindow *parent, vim::Position origin);
void project(shared_ptr<Terminal> term, GtkWindow *parent, bool text, project_search::Options initial = {});
using Commands = vector<project_search::Command>;
IdeProject *integration(const shared_ptr<Terminal> &term) {
    return static_cast<IdeProject *>(g_object_get_data(G_OBJECT(term->vte), "vim-project"));
}

Commands catalog(const shared_ptr<Terminal> &term, GtkWindow *parent, vim::Position origin) {
    Commands commands;
    // These are fixed editor actions. The filter is never sent to Vim.
    auto ready = [weak = weak_ptr(term), origin] {
        auto t = weak.lock();
        return t && origin.ticket && gtk_widget_get_mapped(t->widget()) &&
               vim::same_context(t->vte, origin.ticket);
    };
    auto add_command = [&](const char *name, const char *aliases, auto action) {
        commands.push_back({name, aliases, ready, [weak = weak_ptr(term), action, ready](const string &) {
                                if (auto t = weak.lock(); t && ready()) {
                                    gtk_widget_grab_focus(t->widget());
                                    action(t);
                                }
                            }});
    };
    auto search = [weak = weak_ptr(term), parent, ready](bool todos, const string &query) {
        if (auto t = weak.lock(); t && ready()) {
            gtk_widget_grab_focus(t->widget());
            project_search::Options options;
            options.query = query;
            if (todos) {
                options.regex = true;
                options.mode = project_search::Case::Ignore;
                options.query = R"(\b(?:TODO|FIXME|HACK|XXX|BUG)\b)";
                if (!query.empty()) {
                    g_autofree char *literal = g_regex_escape_string(query.c_str(), -1);
                    options.query += string(".*") + literal;
                }
            }
            project(t, parent, true, std::move(options));
        }
    };
    commands.push_back({"Search project", "find text grep", ready,
                        [search](const string &text) { search(false, text); }, '!'});
    commands.push_back(
        {"Find TODOs", "todo fixme hack", ready, [search](const string &text) { search(true, text); }, '^'});
    add_command("Go to line or column", "goto jump",
                [parent, origin](auto t) { goto_line(t, parent, origin); });
    add_command("Build project…", "make compile", [parent](auto t) { open_build(t, parent); });
    if (auto *git = integration(term)) {
        add_command("Git changes", "simplegit status diff stage unstage",
                    [open = git->changes](auto) { open(); });
        auto git_ready = [ready, hidden = git->is_private] { return ready() && !hidden(); };
        string suffix = git->is_private() ? " · Hidden in private tabs" : "";
        commands.push_back({"Compare Git ref" + suffix, "simplegit compare branch tag", git_ready,
                            [weak = weak_ptr(term), parent, git_ready](const string &ref) {
                                if (auto t = weak.lock(); t && git_ready()) {
                                    auto *window = vim_git::compare_dialog(parent, t->cwd(), ref);
                                    g_signal_connect_object(t->vte, "unmap", G_CALLBACK(gtk_window_destroy),
                                                            window, G_CONNECT_SWAPPED);
                                }
                            },
                            ']'});
        commands.push_back({"Search changed files" + suffix, "simplegit grep changes", git_ready,
                            [weak = weak_ptr(term), parent, git_ready](const string &query) {
                                if (auto t = weak.lock(); t && git_ready()) {
                                    gtk_widget_grab_focus(t->widget());
                                    project_search::Options options;
                                    options.changes_only = true;
                                    options.query = query;
                                    project(t, parent, true, std::move(options));
                                }
                            },
                            '+'});
        commands.push_back(
            project_search::history_command(ready, [open = git->history, ready](const string &query) {
                if (ready())
                    open(query);
            }));
    }
    auto nav = [&](const char *name, const char *aliases, IdeAction action) {
        add_command(name, aliases, [action, origin](auto t) { jump(t, action, origin); });
    };
    nav("Previous buffer", "bprevious", IdeAction::PreviousBuffer);
    nav("Next buffer", "bnext", IdeAction::NextBuffer);
    nav("Back in jump history", "older", IdeAction::Back);
    nav("Forward in jump history", "newer", IdeAction::Forward);
    nav("Previous diagnostic", "cprevious", IdeAction::PreviousDiagnostic);
    nav("Next diagnostic", "cnext", IdeAction::NextDiagnostic);
    nav("Open quickfix", "copen", IdeAction::Quickfix);
    nav("Toggle project explorer", "Lexplore", IdeAction::Explorer);
    nav("Vertical split", "vsplit", IdeAction::VerticalSplit);
    nav("Horizontal split", "split", IdeAction::HorizontalSplit);
    nav("Save current buffer", "write", IdeAction::Save);
    nav("Save all buffers", "wall", IdeAction::SaveAll);
    nav("Close current buffer", "bdelete", IdeAction::CloseBuffer);
    add_command("Open file…", "browse edit", [parent, origin](auto t) { choose_file(t, parent, origin); });
    return commands;
}

void project(shared_ptr<Terminal> term, GtkWindow *parent, bool text, project_search::Options initial) {
    auto origin = vim::navigation_state(term->vte);
    vim::Picker picker;
    shared_ptr<project_search::FileIndex> index;
    if (!text) {
        if (auto *project = integration(term)) {
            picker.shortcuts = project->shortcuts();
            if (!project->is_private()) {
                if (!project->index)
                    project->index = make_shared<project_search::FileIndex>();
                index = project->index;
            }
        }
        picker.load = [weak = weak_ptr(term), origin](vim::Source source, function<void(vim::Choices)> done) {
            auto t = weak.lock();
            if (!t || !gtk_widget_get_mapped(t->widget()) || !vim::same_context(t->vte, origin.ticket))
                return done({{}, "Vim changed. Reopen Quick open."});
            if (auto *project = integration(t);
                source == vim::Source::Recent && project && project->is_private())
                return done({{}, "Recent files are hidden in private tabs."});
            if (source == vim::Source::GitHunks) {
                auto *project = integration(t);
                if (!project || project->is_private())
                    return done({{}, "Git details are hidden in private tabs."});
            }
            if (source == vim::Source::Related)
                source = vim::Source::Document;
            vim::list_choices(t->vte, origin.ticket, source, std::move(done));
        };
        picker.peek = [weak = weak_ptr(term), origin](const vim::Target &target,
                                                      function<void(vim::Peek)> done) {
            auto t = weak.lock();
            if (!t || !gtk_widget_get_mapped(t->widget()) || !vim::same_context(t->vte, origin.ticket))
                return done({"Vim changed. Reopen Quick open."});
            vim::preview_choice(t->vte, origin.ticket, target,
                                [weak, origin, done = std::move(done)](vim::Peek result) {
                                    auto t = weak.lock();
                                    if (!t || !gtk_widget_get_mapped(t->widget()) ||
                                        !vim::same_context(t->vte, origin.ticket))
                                        return done({"Vim changed. Reopen Quick open."});
                                    done(std::move(result));
                                });
        };
        picker.select = [weak = weak_ptr(term), origin](const vim::Target &target) {
            auto t = weak.lock();
            if (!t || !gtk_widget_get_mapped(t->widget()) || !vim::same_context(t->vte, origin.ticket))
                return false;
            gtk_widget_grab_focus(t->widget());
            vim::select_choice(t->vte, origin.ticket, target, feedback(t));
            return true;
        };
    }
    auto *dialog = project_search::picker(
        parent, term->cwd(), text,
        [weak = weak_ptr<Terminal>(term), origin](const Match &file) {
            return open_at(weak.lock(), origin, file);
        },
        text ? Commands{} : catalog(term, parent, origin),
        [weak = weak_ptr(term), origin](const vector<Match> &matches) {
            if (auto t = weak.lock(); t && gtk_widget_get_mapped(t->widget()))
                vim::publish_search(t->vte, origin.ticket, matches, feedback(t));
        },
        std::move(picker), std::move(initial), std::move(index));
    // Another pane may keep the parent window alive after this Vim exits.
    g_signal_connect_object(term->vte, "unmap", G_CALLBACK(gtk_window_destroy), dialog, G_CONNECT_SWAPPED);
}
} // namespace

void forget_ide_index(const shared_ptr<Terminal> &term) {
    if (term && term->vte)
        if (auto *project = integration(term))
            project->index.reset();
}

static void open_build(const shared_ptr<Terminal> &term, GtkWindow *parent) {
    auto origin = vim::navigation_state(term->vte);
    build_dialog(
        parent, term->cwd(),
        [weak = weak_ptr(term)](const BuildLocation &point) {
            auto t = weak.lock();
            return t && open_at(t, vim::navigation_state(t->vte), {point.path, point.line, {}, point.column});
        },
        [weak = weak_ptr(term), origin](const vector<Match> &items) {
            auto t = weak.lock();
            if (!t || !origin.ticket || !gtk_widget_get_mapped(t->widget()) ||
                !vim::same_context(t->vte, origin.ticket))
                return false;
            gtk_widget_grab_focus(t->widget());
            vim::publish_search(t->vte, origin.ticket, items, feedback(t), true);
            return true;
        });
}

GtkWidget *ide_toolbar(shared_ptr<Terminal> term, GtkWindow *parent, IdeProject project) {
    auto *bar = row(2);
    auto *status = add(bar, expand(label("Vim 9", "dim-label")));
    auto *ref = new GWeakRef{};
    g_weak_ref_init(ref, status);
    g_object_set_data_full(G_OBJECT(term->vte), "vim-status", ref, [](gpointer p) {
        auto *ref = static_cast<GWeakRef *>(p);
        g_weak_ref_clear(ref);
        delete ref;
    });
    auto *scroller = add(bar, expand(gtk_scrolled_window_new()));
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
    gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(scroller), true);
    auto *controls = row(1);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroller), controls);
    add(controls, vim_render_switch(term->vte));
    add(controls, vim_language_menu(term, parent, status));
    auto navigation = [&](const char *name, const char *tip, IdeAction action) {
        add(controls, icon(name, tip, [term, parent, action, status] {
                gtk_widget_grab_focus(term->widget());
                if (!ide_action(term, parent, action))
                    gtk_label_set_text(GTK_LABEL(status), "Use Vim 9 Normal mode");
            }));
    };
    navigation("go-previous-symbolic", "Back in Vim jump history", IdeAction::Back);
    navigation("go-next-symbolic", "Forward in Vim jump history", IdeAction::Forward);
    navigation("go-jump-symbolic", "Go to line or line:byte-column", IdeAction::GoTo);
    add(controls, button("Git", project.changes, "Review working tree and staged changes"));
    g_object_set_data_full(G_OBJECT(term->vte), "vim-project", new IdeProject(std::move(project)),
                           [](gpointer p) { delete static_cast<IdeProject *>(p); });
    navigation("folder-open-symbolic", "Quick open in Vim", IdeAction::QuickOpen);
    navigation("system-search-symbolic", "Search project", IdeAction::Search);
    navigation("sidebar-show-symbolic", "Toggle project explorer (Vim netrw)", IdeAction::Explorer);
    navigation("document-save-symbolic", "Save current buffer", IdeAction::Save);
    navigation("document-save-as-symbolic", "Save all buffers", IdeAction::SaveAll);
    add(controls, button("Build…", [term, parent] { open_build(term, parent); }));
    navigation("view-dual-symbolic", "Vertical split", IdeAction::VerticalSplit);
    navigation("view-more-horizontal-symbolic", "Horizontal split", IdeAction::HorizontalSplit);
    navigation("go-previous-symbolic", "Previous buffer", IdeAction::PreviousBuffer);
    navigation("go-next-symbolic", "Next buffer", IdeAction::NextBuffer);
    navigation("go-up-symbolic", "Previous quickfix diagnostic", IdeAction::PreviousDiagnostic);
    navigation("go-down-symbolic", "Next quickfix diagnostic", IdeAction::NextDiagnostic);
    navigation("view-list-symbolic", "Open quickfix", IdeAction::Quickfix);
    return bar;
}

namespace {
void jump(const shared_ptr<Terminal> &term, IdeAction action, vim::Position target) {
    vim::navigate(term->vte, action, target, feedback(term));
}

function<void(vim::LanguageReply)> feedback(const shared_ptr<Terminal> &term) {
    return [weak = weak_ptr(term)](vim::LanguageReply result) {
        auto t = weak.lock();
        if (!t || result.status == "moved")
            return;
        auto *ref = static_cast<GWeakRef *>(g_object_get_data(G_OBJECT(t->vte), "vim-status"));
        g_autoptr(GtkLabel) label = ref ? GTK_LABEL(g_weak_ref_get(ref)) : nullptr;
        if (!label)
            return;
        const char *text = result.status == "end"        ? "No more entries"
                           : result.status == "modified" ? "Save changes first"
                           : result.status == "busy"     ? "Return to Normal mode"
                           : result.status == "changed"  ? "Vim changed · retry"
                           : result.status == "invalid"  ? "Invalid file or position"
                           : result.status == "error"    ? "Vim command failed"
                                                         : "Vim unavailable";
        gtk_label_set_text(label, text);
        gtk_widget_set_tooltip_text(GTK_WIDGET(label), text);
    };
}

void goto_line(const shared_ptr<Terminal> &term, GtkWindow *parent, vim::Position origin) {
    auto *panel = pad(column(10), 16);
    auto *dialog = ui::dialog(parent, "Go to line", 370, -1, panel);
    add(panel, label("Line or line:column  ·  UTF-8 byte column"));
    auto *entry = GTK_ENTRY(add(panel, gtk_entry_new()));
    gtk_entry_set_placeholder_text(entry, "Line or line:column");
    gtk_editable_set_text(GTK_EDITABLE(entry), to_string(origin.line).c_str());
    auto *hint = add(panel, label("Use numbers from 1 to 2147483647.", "error"));
    auto *actions = add(panel, row());
    add(actions, button("Cancel", [dialog] { gtk_window_destroy(dialog); }));
    add(actions, expand(label("")));
    auto *go = add(actions, button("Go", [weak = weak_ptr(term), entry, origin, dialog] {
                       auto target = vim::parse_position(gtk_editable_get_text(GTK_EDITABLE(entry)));
                       if (!target)
                           return;
                       target->ticket = origin.ticket;
                       gtk_window_destroy(dialog);
                       if (auto t = weak.lock(); t && gtk_widget_get_mapped(t->widget())) {
                           gtk_widget_grab_focus(t->widget());
                           jump(t, IdeAction::GoTo, *target);
                       }
                   }));
    visible(hint, false);
    connect(GTK_WIDGET(entry), "changed", [entry, go, hint] {
        bool valid = vim::parse_position(gtk_editable_get_text(GTK_EDITABLE(entry))).has_value();
        gtk_widget_set_sensitive(go, valid);
        visible(hint, !valid);
    });
    gtk_window_set_default_widget(dialog, styled(go, "suggested-action"));
    gtk_entry_set_activates_default(entry, true);
    gtk_window_present(dialog);
    gtk_widget_grab_focus(GTK_WIDGET(entry));
    gtk_editable_select_region(GTK_EDITABLE(entry), 0, -1);
}
} // namespace

bool ide_action(const shared_ptr<Terminal> &term, GtkWindow *parent, IdeAction action) {
    if (!gtk_widget_has_focus(term->widget()) || !gtk_window_is_active(parent))
        return false;
    auto *windows = gtk_window_get_toplevels();
    for (guint i = 0; i < g_list_model_get_n_items(windows); ++i) {
        g_autoptr(GtkWindow) child = GTK_WINDOW(g_list_model_get_item(windows, i));
        if (gtk_window_get_transient_for(child) == parent && gtk_widget_get_visible(GTK_WIDGET(child)))
            return false;
    }
    auto origin = vim::navigation_state(term->vte);
    if (!origin.ticket)
        return false;
    if (action == IdeAction::Build)
        open_build(term, parent);
    else if (action == IdeAction::QuickOpen || action == IdeAction::Search)
        project(term, parent, action == IdeAction::Search);
    else if (action == IdeAction::OpenFileDialog)
        choose_file(term, parent, origin);
    else if (action == IdeAction::GoTo)
        goto_line(term, parent, origin);
    else
        jump(term, action, origin);
    return true;
}
} // namespace temper
