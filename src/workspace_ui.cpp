#include "workspace_ui.hpp"
#include "eva_materials.hpp"
#include "file_access.hpp"
#include "ui.hpp"
#include <algorithm>
#include <filesystem>
#include <utility>

namespace temper::workspace {
namespace {
using namespace std;
using namespace ui;
using Token = shared_ptr<atomic_bool>;
using Snapshot = shared_ptr<const Context>;
struct Result {
    vector<Mission> missions;
    vector<Task> tasks;
    Snapshot snapshot;
    string text, error;
};
void set(GtkWidget *w, const string &s) {
    gtk_label_set_text(GTK_LABEL(w), s.c_str());
    gtk_widget_set_tooltip_text(w, s.c_str());
}
GtkWidget *area(GtkWidget *box, const char *title, GtkTextBuffer *buffer = nullptr) {
    auto *w = buffer ? gtk_text_view_new_with_buffer(buffer) : gtk_text_view_new();
    gtk_accessible_update_property(GTK_ACCESSIBLE(w), GTK_ACCESSIBLE_PROPERTY_LABEL, title, -1);
    auto *v = GTK_TEXT_VIEW(w);
    gtk_text_view_set_editable(v, buffer != nullptr);
    gtk_text_view_set_cursor_visible(v, buffer != nullptr);
    gtk_text_view_set_monospace(v, !buffer);
    gtk_text_view_set_wrap_mode(v, GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin(v, 14);
    gtk_text_view_set_right_margin(v, 14);
    gtk_text_view_set_top_margin(v, 12);
    gtk_text_view_set_bottom_margin(v, 12);
    gtk_text_view_set_pixels_below_lines(v, 2);
    auto *frame = add(box, scroll(w));
    gtk_scrolled_window_set_has_frame(GTK_SCROLLED_WINDOW(frame), true);
    if (buffer) {
        gtk_widget_set_vexpand(frame, false);
        gtk_widget_set_size_request(frame, -1, 76);
    } else
        gtk_text_buffer_set_enable_undo(gtk_text_view_get_buffer(v), false);
    return w;
}
// Catalog rows carry descriptive metadata only. Opening a row requires
// another read of that exact mission at the selected revision.
void choose_mission(GtkWindow *parent, vector<Mission> missions,
                    function<void(const string &, int64_t)> pick) {
    auto *root = pad(column(12), 18);
    auto *dialogue = dialog(parent, "Workspace · Missions", 740, 540, root);
    auto *head = add(root, row(12));
    add(head, expand(label("Saved missions", "title")));
    auto *count = add(head, label("", "muted"));
    add(head, icon("window-close-symbolic", "Close   Esc", [dialogue] { gtk_window_destroy(dialogue); }));
    auto *search = add(root, gtk_entry_new());
    gtk_entry_set_placeholder_text(GTK_ENTRY(search), "Search by title, ID, goal, repository or path");
    gtk_entry_set_max_length(GTK_ENTRY(search), 256);
    auto *rows = column(6);
    add(root, scroll(rows));
    auto *empty = add(rows, pad(label(missions.empty() ? "This Workspace has no saved missions."
                                                       : "No matching missions. Try a different search.",
                                      "muted"),
                                12));
    auto *hint =
        add(root, label("Choose a mission to load its tasks. Press Enter to open the first match.", "muted"));
    visible(hint, !missions.empty());
    // ui::connect copies its callable for each signal. Keep the search index
    // shared so typing never copies every goal and repository path.
    auto entries = make_shared<vector<pair<GtkWidget *, string>>>();
    auto line = [](string s) {
        ranges::replace_if(s, [](char c) { return c == '\t' || c == '\n'; }, ' ');
        return s;
    };
    for (auto &m : missions) {
        auto *item = add(rows, styled(button("",
                                             [dialogue, pick, id = m.id, revision = m.revision] {
                                                 gtk_window_destroy(dialogue);
                                                 pick(id, revision);
                                             }),
                                      "flat"));
        auto *body = pad(column(4), 6);
        gtk_button_set_child(GTK_BUTTON(item), body);
        auto *title = add(body, row(12));
        add(title, expand(label(line(m.title), "heading")));
        add(title, label("v" + to_string(m.revision), "muted"));
        add(body, label(m.id, "good"));
        add(body, label(line(m.goal), "muted"));
        string detail = m.goal + "\n\nEnvironment   " + m.environment;
        string names;
        unsigned links = 0;
        for (auto &repo : m.repositories) {
            detail += "\n" + repo.name + "    " + repo.path;
            names += (names.empty() ? "" : "   ·   ") + repo.name;
            links += repo.runs;
        }
        auto *info = add(body, row(12));
        add(info, expand(label(names.empty() ? "No repositories" : names, "muted")));
        add(info, label(to_string(links) + (links == 1 ? " linked run" : " linked runs"), "muted"));
        auto tip = m.title + "\n" + m.id + "\n" + detail;
        if (g_utf8_strlen(tip.c_str(), -1) > 520)
            tip = take(g_utf8_substring(tip.c_str(), 0, 519)) + "…";
        gtk_widget_set_tooltip_text(item, tip.c_str());
        entries->emplace_back(item, local::fold(m.title + "\n" + m.id + "\n" + detail));
    }
    auto update = [search, count, empty, entries] {
        auto query = local::fold(gtk_editable_get_text(GTK_EDITABLE(search)));
        size_t n = 0;
        for (auto &[item, text] : *entries) {
            bool match = query.empty() || text.find(query) != string::npos;
            visible(item, match);
            n += match;
        }
        set(count, to_string(n) + " of " + to_string(entries->size()));
        visible(empty, !n);
    };
    update();
    connect(search, "changed", std::move(update));
    connect(search, "activate", [rows] {
        for (auto *w = gtk_widget_get_first_child(rows); w; w = gtk_widget_get_next_sibling(w))
            if (GTK_IS_BUTTON(w) && gtk_widget_get_visible(w)) {
                g_signal_emit_by_name(w, "clicked");
                return;
            }
    });
    gtk_window_present(dialogue);
    gtk_widget_grab_focus(search);
}
struct Browser {
    GtkWindow *win{};
    GtkWidget *catalog{}, *entry{}, *load{}, *filter{}, *list{}, *counts{}, *heading{}, *subtitle{},
        *preview{}, *sheet{}, *inspect{}, *verify{}, *use{}, *status{}, *cancel{}, *spinner{}, *question{};
    vector<Task> tasks;
    string bound_task;
    Review review;
    Snapshot selection;
    Token token;
    bool fixed = false;
    ~Browser() { stop(); }
    void stop() {
        if (token)
            *token = true;
        token.reset();
    }
    void say(const string &s, bool error = false) {
        set(status, s);
        if (error)
            gtk_widget_add_css_class(status, "error");
        else
            gtk_widget_remove_css_class(status, "error");
    }
    void busy(bool on) {
        if (on) {
            visible(cancel, true);
            if (!question || !gtk_widget_has_focus(question))
                gtk_widget_grab_focus(cancel);
        }
        gtk_widget_set_sensitive(entry, !on);
        gtk_widget_set_sensitive(load, !on);
        if (catalog)
            gtk_widget_set_sensitive(catalog, !on);
        gtk_widget_set_sensitive(list, !on);
        gtk_widget_set_sensitive(filter, !on && !tasks.empty());
        gtk_widget_set_sensitive(verify, !on && bool(selection));
        gtk_widget_set_sensitive(use, !on && bool(selection));
        gtk_widget_set_sensitive(inspect, !on && bool(selection));
        if (!on && gtk_window_get_focus(win) == cancel)
            gtk_widget_grab_focus(selection ? preview : !tasks.empty() ? filter : fixed ? load : entry);
        visible(cancel, on);
        visible(spinner, on);
        gtk_spinner_set_spinning(GTK_SPINNER(spinner), on);
    }
    void show_text(const string &s) {
        auto *v = GTK_TEXT_VIEW(preview);
        auto *b = gtk_text_view_get_buffer(v);
        // Unmap the scrolled text before invalidating a long, selected buffer.
        // Its scrollbar must not be snapshotted against stale geometry.
        if (s.empty())
            gtk_stack_set_visible_child_name(GTK_STACK(sheet), "empty");
        gtk_text_buffer_set_text(b, s.c_str(), int(s.size()));
        if (s.empty())
            return;
        gtk_stack_set_visible_child_name(GTK_STACK(sheet), "content");
        GtkTextIter start;
        gtk_text_buffer_get_start_iter(b, &start);
        gtk_text_buffer_place_cursor(b, &start);
        gtk_text_view_scroll_to_mark(v, gtk_text_buffer_get_insert(b), 0, true, 0, 0);
    }
    void deselect() {
        selection.reset();
        for (auto *item = gtk_widget_get_first_child(list); item; item = gtk_widget_get_next_sibling(item))
            gtk_widget_remove_css_class(item, "tab-active");
        set(heading, "Saved materials");
        set(subtitle, "Choose a task to check its saved revision and sources.");
        show_text("");
        for (auto *w : {verify, use, inspect})
            gtk_widget_set_sensitive(w, false);
    }
    void clear_project() {
        stop();
        tasks.clear();
        gtk_editable_set_text(GTK_EDITABLE(filter), "");
        clear(list);
        set(counts, "Project tasks");
        deselect();
        busy(false);
    }
    void draw() {
        clear(list);
        auto q = local::fold(gtk_editable_get_text(GTK_EDITABLE(filter)));
        size_t matches = 0;
        for (size_t i = 0; i < tasks.size(); ++i) {
            auto &t = tasks[i];
            if (!q.empty() &&
                local::fold(t.repository + " " + t.task_id + " " + t.run_id).find(q) == string::npos)
                continue;
            ++matches;
            auto *button_row = add(list, styled(button("", [this, i] { open(i); }), "flat"));
            auto *content = column(3);
            auto name = filesystem::path(t.repository).filename().string();
            if (name.empty())
                name = "Task";
            add(content, label(name + "   ·   " + t.task_id.substr(0, 8), "heading"));
            add(content, label("Run   " + t.run_id, "muted"));
            gtk_button_set_child(GTK_BUTTON(button_row), content);
            auto tip = t.repository + "\n" + t.task_id + "\n" + t.run_id;
            gtk_widget_set_tooltip_text(button_row, tip.c_str());
            if (selection && selection->task == t)
                gtk_widget_add_css_class(button_row, "tab-active");
        }
        set(counts,
            to_string(matches) + " of " + to_string(tasks.size()) + " tasks" +
                (tasks.empty() ? "" : "   ·   Project v" + to_string(tasks.front().project_revision)));
        if (!matches)
            add(list, pad(label(tasks.empty() ? "No linked tasks" : "No matching tasks", "muted"), 10));
    }
    void fetch(function<Result(const atomic_bool &)> work, function<void(Result)> done, const char *message) {
        if (token)
            return;
        token = make_shared<atomic_bool>(false);
        busy(true);
        say(message);
        local::background<Result>(
            GTK_WIDGET(win),
            [job = token, work = std::move(work)] {
                try {
                    return work(*job);
                } catch (const exception &e) {
                    Result r;
                    r.error = e.what();
                    return r;
                }
            },
            [this, job = token, done = std::move(done)](Result r) {
                if (token != job || *job)
                    return;
                token.reset();
                if (!r.error.empty()) {
                    deselect();
                    draw();
                    busy(false);
                    gtk_widget_grab_focus(load);
                    return say(r.error, true);
                }
                done(std::move(r));
                busy(false);
            });
    }
    void browse() {
        if (fixed || review || token)
            return;
        // An exploratory search must not discard an open preview on Escape.
        fetch(
            [](const atomic_bool &stop) {
                Result r;
                r.missions = list_missions(stop);
                return r;
            },
            [this](Result r) {
                say(selection ? "Still showing the previous selection. Use Ctrl+R to verify its sources."
                              : "Choose a saved mission or enter its ID.");
                choose_mission(win, std::move(r.missions), [this](const string &id, int64_t revision) {
                    gtk_editable_set_text(GTK_EDITABLE(entry), id.c_str());
                    reload(revision);
                });
            },
            "Reading saved missions from the local Workspace host…");
    }
    void reload(int64_t expected_revision = 0) {
        if (token)
            return;
        string project = gtk_editable_get_text(GTK_EDITABLE(entry));
        clear_project();
        if (project.empty())
            return say("Enter a saved Workspace Mission ID.", true);
        fetch(
            [project, expected_revision](const atomic_bool &stop) {
                Result r;
                r.tasks = list_tasks(project, stop, expected_revision);
                return r;
            },
            [this](Result r) {
                tasks = std::move(r.tasks);
                if (!bound_task.empty())
                    erase_if(tasks, [&](auto &t) { return t.task_id != bound_task; });
                draw();
                say(tasks.empty() ? "This project has no matching saved tasks."
                                  : "Choose a task to inspect its saved materials. Nothing is sent to Eva.");
            },
            "Reading the saved mission from the local Workspace host…");
    }
    void open(size_t i) {
        if (token || i >= tasks.size())
            return;
        deselect();
        fetch(
            [t = tasks[i]](const atomic_bool &stop) {
                Result r;
                r.snapshot = make_shared<Context>(load_context(t, stop));
                r.text = materials::workspace_preview(*r.snapshot);
                return r;
            },
            [this](Result r) {
                selection = std::move(r.snapshot);
                auto &c = *selection;
                set(heading, "Task   " + c.task.task_id);
                set(subtitle, "Revision " + to_string(c.revision) + "    ·    " +
                                  to_string(c.materials.size()) + " items    ·    " + c.cwd);
                show_text(r.text);
                draw();
                say("Checked the project, task run and sources. The saved materials are read only.");
            },
            "Checking task ownership and material sources…");
    }
    void recheck() {
        if (!selection || token)
            return;
        fetch(
            [before = selection](const atomic_bool &stop) {
                verify_context(*before, stop);
                return Result{};
            },
            [this](Result) { say("Verified again. All saved materials and source references still match."); },
            "Rechecking the saved revision and every source…");
    }
    void take_snapshot() {
        if (!selection || !review || token)
            return;
        auto *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(question));
        GtkTextIter first, last;
        gtk_text_buffer_get_bounds(b, &first, &last);
        if (gtk_text_buffer_get_char_count(b) > 8192)
            return say("Shorten the question before review.", true);
        auto q = take(gtk_text_buffer_get_text(b, &first, &last, true));
        auto *p = q.c_str();
        while (*p && g_unichar_isspace(g_utf8_get_char(p)))
            p = g_utf8_next_char(p);
        if (!*p || q.size() > 8192)
            return say("Write a question of up to 8,192 UTF-8 bytes.", true);
        auto callback = std::move(review);
        auto snapshot = selection;
        gtk_window_destroy(win);
        callback(std::move(snapshot));
    }
    void build(GtkWindow *parent, const string &project, GtkTextBuffer *buffer) {
        auto *root = pad(column(12), 18);
        win = dialog(parent, "Workspace · Saved materials", 980, review ? 740 : 640, root);
        auto *top = add(root, row(12));
        add(top, expand(label("Workspace materials", "title")));
        add(top, label("READ ONLY", "good"));
        add(top, icon("window-close-symbolic", "Close   Esc", [this] { gtk_window_destroy(win); }));
        auto *source = add(root, row(8));
        add(source, label("Mission ID", "heading"));
        entry = add(source, expand(gtk_entry_new()));
        gtk_entry_set_max_length(GTK_ENTRY(entry), 128);
        gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "Project ID saved in Anvil or Forge");
        gtk_editable_set_enable_undo(GTK_EDITABLE(entry), false);
        gtk_editable_set_text(GTK_EDITABLE(entry), project.c_str());
        fixed = !project.empty();
        gtk_editable_set_editable(GTK_EDITABLE(entry), !fixed);
        if (!fixed && !review)
            catalog =
                add(source, button("Missions…", [this] { browse(); }, "Search saved missions   Ctrl+L"));
        load = add(source, styled(button(
                                      "Load tasks", [this] { reload(); }, "Load saved project   F5"),
                                  "suggested-action"));
        add(root, label("Uses the running local Workspace host. Only saved, unlocked tasks in this mission "
                        "can be reviewed.",
                        "muted"));
        auto *split = add(root, expand(row(16), true));
        auto *left = add(split, column(8));
        gtk_widget_set_size_request(left, 274, -1);
        gtk_widget_set_hexpand(left, false);
        counts = add(left, label("Project tasks", "heading"));
        filter = add(left, gtk_entry_new());
        gtk_entry_set_max_length(GTK_ENTRY(filter), 128);
        gtk_entry_set_placeholder_text(GTK_ENTRY(filter), "Filter by repository, task or run");
        list = column(4);
        add(left, scroll(list));
        add(split, gtk_separator_new(GTK_ORIENTATION_VERTICAL));
        auto *right = add(split, expand(column(9), true));
        heading = add(right, label("", "heading"));
        subtitle = add(right, label("", "muted"));
        sheet = add(right, expand(gtk_stack_new(), true));
        auto *empty = styled(column(10), "card");
        gtk_stack_add_named(GTK_STACK(sheet), empty, "empty");
        auto *hint = add(empty, expand(column(10), true));
        gtk_widget_set_halign(hint, GTK_ALIGN_CENTER);
        gtk_widget_set_valign(hint, GTK_ALIGN_CENTER);
        auto *doc = add(hint, gtk_image_new_from_icon_name("text-x-generic-symbolic"));
        gtk_image_set_pixel_size(GTK_IMAGE(doc), 40);
        gtk_widget_set_halign(add(hint, label("No materials selected", "heading")), GTK_ALIGN_CENTER);
        add(hint, label("Load tasks, then choose a saved run.", "muted"));
        auto *content = column();
        gtk_stack_add_named(GTK_STACK(sheet), content, "content");
        preview = area(content, "Saved project materials");
        if (review && buffer) {
            add(right, label("Question   ·   Shared with Ask Eva", "heading"));
            question = area(right, "Question about Workspace materials", buffer);
        }
        auto *controls = add(right, row());
        verify = add(controls, button(
                                   "Verify sources", [this] { recheck(); },
                                   "Recheck the saved revision and sources   Ctrl+R"));
        inspect = add(controls, button("Copy task ID", [this] {
                          if (selection && !token)
                              copy(heading, selection->task.task_id);
                      }));
        add(controls, expand(label("")));
        use = add(controls, styled(button(
                                       "Review question", [this] { take_snapshot(); },
                                       "Review the exact question and saved materials. Nothing is sent yet."),
                                   "suggested-action"));
        visible(use, bool(review) && buffer);
        auto *bar = add(root, styled(row(), "footer"));
        spinner = add(bar, gtk_spinner_new());
        status = add(bar, expand(label("", "muted")));
        cancel = add(bar, button("Cancel", [this] {
                         stop();
                         busy(false);
                         say("Cancelled. No new results loaded.");
                     }));
        connect(entry, "activate", [this] { reload(); });
        connect(entry, "changed", [this] {
            clear_project();
            say("Load the new mission to see its linked tasks.");
        });
        connect(filter, "changed", [this] {
            if (tasks.empty())
                return;
            deselect();
            draw();
            say("Select a matching task to review its materials.");
        });
        connect(filter, "activate", [this] {
            if (auto *first = gtk_widget_get_first_child(list); first && GTK_IS_BUTTON(first))
                g_signal_emit_by_name(first, "clicked");
        });
        auto *keys = gtk_event_controller_key_new();
        gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
        g_signal_connect(keys, "key-pressed",
                         G_CALLBACK(+[](GtkEventControllerKey *, guint key, guint, GdkModifierType state,
                                        Browser *self) -> gboolean {
                             auto mods = state & gtk_accelerator_get_default_mod_mask();
                             if (self->token)
                                 return false;
                             if (!mods && key == GDK_KEY_F5)
                                 self->reload();
                             else if (mods == GDK_CONTROL_MASK && key == GDK_KEY_l && self->catalog)
                                 self->browse();
                             else if (mods == GDK_CONTROL_MASK && key == GDK_KEY_f && !self->tasks.empty()) {
                                 gtk_widget_grab_focus(self->filter);
                                 gtk_editable_select_region(GTK_EDITABLE(self->filter), 0, -1);
                             } else if (mods == GDK_CONTROL_MASK && key == GDK_KEY_r)
                                 self->recheck();
                             else
                                 return false;
                             return true;
                         }),
                         this);
        gtk_widget_add_controller(GTK_WIDGET(win), keys);
        connect(GTK_WIDGET(win), "unmap", [this] { stop(); });
        g_object_set_data_full(G_OBJECT(win), "temper-workspace", this,
                               [](gpointer p) { delete static_cast<Browser *>(p); });
        clear_project();
        say(fixed ? "Load tasks for this Eva project. Your local materials draft stays separate."
                  : "Press Ctrl+L to find a mission or enter its ID to load saved tasks.");
        gtk_window_present(win);
        gtk_widget_grab_focus(fixed ? load : entry);
    }
};
} // namespace
GtkWindow *browse_materials(GtkWindow *parent, const std::string &project, const std::string &task,
                            GtkTextBuffer *question, Review review) {
    auto *view = new Browser;
    view->bound_task = task;
    view->review = std::move(review);
    view->build(parent, project, question);
    return view->win;
}
} // namespace temper::workspace
