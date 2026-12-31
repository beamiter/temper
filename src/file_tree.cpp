#include "file_access.hpp"
#include "file_ops.hpp"
#include "files.hpp"
#include "notebook.hpp"
#include "ui.hpp"
#include <algorithm>
#include <dirent.h>
#include <map>
#include <optional>
#include <set>
#include <sys/stat.h>
#include <vector>

namespace temper {
namespace {
using namespace std;
using namespace local;
using namespace ui;
using Operation = file_ops::Action;
using Request = file_ops::Request;
constexpr size_t max_selected = 128, max_entries = 1024;
constexpr auto tree_key = "temper-local-files";

struct Item {
    string path;
    bool dir{};
    uint64_t device{}, inode{};
    string name() const { return fs::path(path).filename().string(); }
    bool operator==(const Item &) const = default;
};

bool same_item(const Item &item) {
    if (!valid_path(item.path))
        return false;
    Fd ref{lookup(item.path)};
    struct stat st{};
    return !fstat(ref.fd, &st) && st.st_dev == item.device && st.st_ino == item.inode &&
           (item.dir ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode));
}

using FolderId = pair<dev_t, ino_t>;
struct ParentChoice {
    Item origin;
    FolderId target;
};

struct Listing {
    Item base;
    vector<Item> entries;
    vector<FolderId> ancestors;
    bool clipped = false;
    string error;
};

// Capture the parents from / downwards during the existing O_PATH walk. Only
// the tree's root listing needs these IDs, not each expanded subdirectory.
int lookup_with_parents(const string &path, vector<FolderId> &ancestors) {
    Fd dir{open("/", O_PATH | O_DIRECTORY | O_CLOEXEC)};
    for (const auto &part : fs::path(path).relative_path()) {
        struct stat st{};
        if (fstat(dir.fd, &st) || !S_ISDIR(st.st_mode))
            return -1;
        ancestors.emplace_back(st.st_dev, st.st_ino);
        int next = descend(dir, part);
        if (next < 0)
            return -1;
        dir.fd = next;
    }
    return exchange(dir.fd, -1);
}

Listing scan(const string &path, bool tree_root = false, const optional<ParentChoice> &choice = {}) {
    Listing result;
    auto fail = [&](const char *message) {
        result.error = message;
        return std::move(result);
    };
    if (!valid_path(path))
        return fail("Enter a valid local path.");
    Fd ref{tree_root ? lookup_with_parents(path, result.ancestors) : lookup(path)};
    struct stat st{};
    if (fstat(ref.fd, &st) || (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode)))
        return fail("Cannot open this path. Check permissions and avoid links.");
    if (choice && (choice->target != FolderId{st.st_dev, st.st_ino} || !same_item(choice->origin)))
        return fail("Folder changed. Refresh and try again.");
    result.base = {path, S_ISDIR(st.st_mode), st.st_dev, st.st_ino};
    if (!result.base.dir)
        return result;
    Fd dir{openat(ref.fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    auto close_dir = [](DIR *p) { closedir(p); };
    unique_ptr<DIR, decltype(close_dir)> stream(fdopendir(dir.fd), close_dir);
    if (!stream)
        return fail("Cannot read this directory.");
    dir.fd = -1; // fdopendir took ownership
    while (true) {
        errno = 0;
        auto *entry = readdir(stream.get());
        if (!entry) {
            if (errno)
                return fail("Directory changed while reading.");
            break;
        }
        string name(entry->d_name);
        if (name == "." || name == "..")
            continue;
        if (result.entries.size() == max_entries) {
            result.clipped = true;
            break;
        }
        auto child = (fs::path(path) / name).string();
        if (!valid_path(child) || fstatat(dirfd(stream.get()), name.c_str(), &st, AT_SYMLINK_NOFOLLOW) ||
            (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode)))
            continue;
        result.entries.push_back({std::move(child), S_ISDIR(st.st_mode), st.st_dev, st.st_ino});
    }
    ranges::sort(result.entries,
                 [](const Item &a, const Item &b) { return a.dir != b.dir ? a.dir : a.path < b.path; });
    return result;
}

string resolve(const string &base, const string &entry) {
    if (entry.empty())
        return {};
    fs::path path(entry);
    if (entry == "~" || entry.starts_with("~/"))
        path = fs::path(g_get_home_dir()) / (entry == "~" ? "" : entry.substr(2));
    if (path.is_relative())
        path = fs::path(base) / path;
    path = path.lexically_normal();
    if (!path.has_filename())
        path = path.parent_path();
    return path.string();
}

bool single_name(const string &name) {
    return !name.empty() && name != "." && name != ".." && name.find('/') == name.npos &&
           name.size() <= 255 && valid_path("/" + name);
}

// Collapse nested selections. Moving or trashing a selected directory already
// covers its children. Never apply an operation twice to overlapping paths.
vector<Item> top_level(vector<Item> selected) {
    set<string> directories;
    for (auto &item : selected)
        if (item.dir)
            directories.insert(item.path);
    erase_if(selected, [&](const Item &item) {
        auto parent = fs::path(item.path).parent_path();
        while (!parent.empty() && parent != parent.root_path()) {
            if (directories.contains(parent.string()))
                return true;
            parent = parent.parent_path();
        }
        return false;
    });
    return selected;
}

struct Tree : enable_shared_from_this<Tree> {
    GtkWidget *panel{}, *location{}, *filter{}, *rows{}, *hidden{}, *multiple{}, *status{}, *back{},
        *forward{}, *up{}, *root_menu{}, *tools{}, *actions{}, *paste_button{}, *parents{};
    function<void(string)> open, edit;
    function<bool(string)> open_notebook;
    function<string()> current;
    function<FilePathInsert()> capture_insert;
    bool writable = true, writing = false, navigating = false, cut = false;
    string root, last_shell, pending_shell, following, notice;
    vector<string> history;
    size_t position = 0, generation = 0, path_request = 0;
    map<string, Listing> loaded;
    set<string> expanded, fetching;
    vector<Item> selected, clipboard;
    map<GtkWidget *, Item> row_items;

    bool ready() const { return !writing && !navigating && loaded.contains(root); }
    bool live(size_t token) const { return token == generation && ready() && gtk_widget_get_mapped(panel); }
    GtkWindow *parent() const { return GTK_WINDOW(gtk_widget_get_root(panel)); }

    void note(const string &text, bool error = false) {
        gtk_label_set_text(GTK_LABEL(status), text.c_str());
        gtk_widget_set_tooltip_text(status, text.c_str());
        if (error)
            gtk_widget_add_css_class(status, "bad");
        else
            gtk_widget_remove_css_class(status, "bad");
    }
    void update() {
        const bool active = ready();
        gtk_widget_set_sensitive(back, !writing && position > 0);
        gtk_widget_set_sensitive(forward, !writing && position + 1 < history.size());
        gtk_widget_set_sensitive(up, !writing && !root.empty() && root != "/");
        gtk_entry_set_icon_sensitive(GTK_ENTRY(location), GTK_ENTRY_ICON_SECONDARY, active && root != "/");
        if (!active && parents)
            gtk_popover_popdown(GTK_POPOVER(parents));
        gtk_widget_set_sensitive(rows, active);
        gtk_widget_set_sensitive(root_menu, active);
        gtk_widget_set_sensitive(tools, !writing);
        gtk_editable_set_editable(GTK_EDITABLE(location), !writing);
        gtk_widget_set_sensitive(paste_button, active && !clipboard.empty());
        gtk_widget_set_visible(paste_button, !clipboard.empty());
        gtk_widget_set_visible(actions, writable);
        if (!active)
            return;
        string summary;
        if (!selected.empty())
            summary = to_string(selected.size()) + " selected";
        else if (!notice.empty())
            summary = notice;
        else if (!clipboard.empty())
            summary = (cut ? "Move " : "Copy ") + to_string(clipboard.size()) + " · Choose a folder";
        else if (loaded.at(root).clipped)
            summary = "First 1024 entries";
        else
            summary = to_string(row_items.size()) + " shown";
        note(summary);
    }

    // A displayed path may have been replaced before the next click.
    // Discard the result after navigation, refresh or hiding the panel.
    void checked(const vector<Item> &items, ui::Action launch) {
        if (!ready())
            return;
        background<bool>(
            panel, [items] { return ranges::all_of(items, same_item); },
            [this, launch = std::move(launch), token = generation](bool ok) {
                if (!live(token))
                    return;
                if (ok)
                    launch();
                else
                    note("Item changed or unavailable. Refresh and try again.", true);
            });
    }
    void checked(const Item &item, ui::Action launch) { checked(vector<Item>{item}, std::move(launch)); }

    void preview(const Item &item) {
        if (open_notebook && is_notebook_path(item.path) && open_notebook(item.path))
            return;
        preview_selected_file(parent(), item.path);
    }

    void reset_navigation() {
        ++generation;
        following.clear();
        fetching.clear();
        navigating = false;
        gtk_editable_set_text(GTK_EDITABLE(location), root.c_str());
        update();
    }
    void follow_shell(const string &cwd) {
        if (writing) {
            pending_shell = cwd;
            return;
        }
        if (!following.empty() && cwd == following)
            return;
        if (cwd.empty() || cwd == last_shell) {
            if (!following.empty() && !root.empty())
                reset_navigation();
            return;
        }
        navigate(cwd, {}, false, true);
    }

    void navigate(string path, optional<size_t> step = {}, bool allow_file = false, bool follow = false,
                  optional<ParentChoice> choice = {}) {
        if (writing)
            return;
        if (path.empty()) {
            reset_navigation();
            note("No local directory available.", true);
            return;
        }
        path = resolve(root, path);
        following = follow ? path : "";
        auto token = ++generation;
        fetching.clear();
        navigating = true;
        update();
        note("Opening…");
        background<Listing>(
            panel, [path, choice = std::move(choice)] { return scan(path, true, choice); },
            [this, step, token, allow_file, follow,
             draft = string(gtk_editable_get_text(GTK_EDITABLE(location)))](Listing listing) {
                if (token != generation)
                    return;
                navigating = false;
                following.clear();
                bool editing = draft != gtk_editable_get_text(GTK_EDITABLE(location));
                auto target = listing.base;
                if (!listing.error.empty() || !target.dir) {
                    if (!editing)
                        gtk_editable_set_text(GTK_EDITABLE(location), root.c_str());
                    update();
                    if (!listing.error.empty() || !allow_file)
                        note(listing.error.empty() ? "Choose a directory." : listing.error, true);
                    else if (gtk_widget_get_mapped(panel))
                        preview(target);
                    return;
                }
                bool changed = root != target.path || history.empty();
                if (step)
                    position = *step;
                else if (changed) {
                    if (!history.empty())
                        history.resize(position + 1);
                    history.push_back(target.path);
                    if (history.size() > 128)
                        history.erase(history.begin());
                    position = history.size() - 1;
                }
                root = target.path;
                if (follow)
                    last_shell = root;
                loaded.clear();
                selected.clear();
                if (changed) {
                    expanded.clear();
                    notice.clear();
                    gtk_editable_set_text(GTK_EDITABLE(filter), "");
                }
                loaded.emplace(root, std::move(listing));
                gtk_widget_set_tooltip_text(location, root.c_str());
                if (!editing) {
                    gtk_editable_set_text(GTK_EDITABLE(location), root.c_str());
                    auto *owner = gtk_widget_get_root(panel);
                    auto *focus = owner ? gtk_root_get_focus(owner) : nullptr;
                    if (focus && gtk_widget_is_ancestor(focus, location))
                        gtk_editable_select_region(GTK_EDITABLE(location), 0, -1);
                    else
                        gtk_editable_set_position(GTK_EDITABLE(location), -1);
                }
                render();
            });
    }
    void show_parents() {
        if (parents || !live(generation) || root == "/")
            return;
        // Build from the last successful listing, never from an address draft.
        // Keep the paths separate from the abbreviated, ellipsized UI labels.
        auto *menu = parents = gtk_popover_new();
        gtk_widget_set_vexpand(menu, false);
        gtk_widget_set_parent(menu, gtk_widget_get_parent(location));
        gtk_popover_set_has_arrow(GTK_POPOVER(menu), false);
        auto *body = column(4);
        gtk_popover_set_child(GTK_POPOVER(menu), body);
        add(body, pad(label("Parent folders", "sidehead"), 6));
        auto *list = gtk_list_box_new();
        auto *view = GTK_SCROLLED_WINDOW(add(body, scroll(list)));
        gtk_widget_set_vexpand(GTK_WIDGET(view), false);
        gtk_widget_set_size_request(GTK_WIDGET(view), clamp(gtk_widget_get_width(panel) - 10, 230, 340), -1);
        gtk_scrolled_window_set_max_content_height(view, 320);
        gtk_scrolled_window_set_propagate_natural_height(view, true);
        gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_SINGLE);
        auto home = string(g_get_home_dir());
        vector<size_t> ends;
        for (auto path = fs::path(root).parent_path(); !path.empty(); path = path.parent_path()) {
            ends.push_back(path.native().size());
            auto *line = pad(row(8), 4);
            add(line, label(to_string(ends.size()), "muted"));
            auto *info = add(line, expand(column(1)));
            auto name = path == "/" ? "/" : path == home ? "Home" : path.filename().string();
            auto text = path.string();
            if (text == home || text.starts_with(home + "/"))
                text.replace(0, home.size(), "~");
            gtk_label_set_ellipsize(GTK_LABEL(add(info, label(name))), PANGO_ELLIPSIZE_MIDDLE);
            auto *full = add(info, label(text, "caption"));
            gtk_label_set_ellipsize(GTK_LABEL(full), PANGO_ELLIPSIZE_START);
            gtk_widget_set_tooltip_text(line, path.c_str());
            gtk_list_box_append(GTK_LIST_BOX(list), line);
            if (path == path.root_path())
                break;
        }
        using Pick = function<void(int)>;
        auto *activate =
            new Pick([weak = weak_from_this(), token = generation, menu, ends = std::move(ends)](int index) {
                auto self = weak.lock();
                if (!self || self->parents != menu || !self->live(token) || index < 0 ||
                    size_t(index) >= ends.size())
                    return;
                auto path = self->root.substr(0, ends[index]);
                gtk_popover_popdown(GTK_POPOVER(menu));
                if (!self->live(token))
                    return;
                const auto &listing = self->loaded.at(self->root);
                if (listing.ancestors.size() != ends.size())
                    return self->note("Folder changed. Refresh and try again.", true);
                auto target = listing.ancestors[ends.size() - 1 - index];
                self->navigate(std::move(path), {}, false, false, ParentChoice{listing.base, target});
            });
        g_signal_connect_data(
            list, "row-activated", G_CALLBACK(+[](GtkListBox *, GtkListBoxRow *row, Pick *pick) {
                auto run = *pick;
                run(gtk_list_box_row_get_index(row));
            }),
            activate, [](gpointer p, GClosure *) { delete static_cast<Pick *>(p); }, G_CONNECT_DEFAULT);
        connect(menu, "closed", [weak = weak_from_this(), menu] {
            if (auto self = weak.lock(); self && self->parents == menu)
                self->parents = nullptr;
            g_object_ref(menu);
            later([menu] {
                if (gtk_widget_get_parent(menu))
                    gtk_widget_unparent(menu);
                g_object_unref(menu);
            });
        });
        install_keys(menu);
        gtk_widget_grab_focus(location);
        gtk_popover_popup(GTK_POPOVER(menu));
        gtk_widget_grab_focus(GTK_WIDGET(gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), 0)));
    }
    void move_history(bool next) {
        if (next ? position + 1 < history.size() : position > 0) {
            const size_t target = next ? position + 1 : position - 1;
            navigate(history[target], target);
        }
    }
    void expand_directory(const Item &entry) {
        if (loaded.contains(entry.path)) {
            if (!expanded.erase(entry.path))
                expanded.insert(entry.path);
            render();
        } else if (!fetching.contains(entry.path)) {
            expanded.insert(entry.path);
            fetch(entry);
        }
    }
    void fetch(Item entry) {
        if (fetching.size() >= 16 || !fetching.insert(entry.path).second)
            return;
        background<Listing>(
            panel, [path = entry.path] { return scan(path); },
            [this, entry, token = generation](Listing listing) {
                if (token != generation)
                    return;
                fetching.erase(entry.path);
                if (!listing.error.empty() || listing.base != entry) {
                    expanded.erase(entry.path);
                    note("Folder unavailable or changed. Refresh the list.", true);
                    return;
                }
                loaded[entry.path] = std::move(listing);
                render();
            });
    }

    void submit(vector<Request> jobs) {
        if (!ready() || !writable || jobs.empty())
            return;
        writing = true;
        ++generation;
        fetching.clear();
        update();
        note("Working…");
        background<file_ops::BatchResult>(
            panel, [jobs = std::move(jobs)] { return file_ops::run_batch(jobs); },
            [this](file_ops::BatchResult result) {
                writing = false;
                for (const auto &job : result.completed) {
                    if (job.action == Operation::Move || job.action == Operation::Rename ||
                        job.action == Operation::Trash) {
                        erase_if(clipboard, [&](const Item &item) {
                            return item.path == job.source && item.device == job.device &&
                                   item.inode == job.inode;
                        });
                    }
                    if (!job.destination.empty()) {
                        auto parent_dir = fs::path(job.destination).parent_path().string();
                        if (parent_dir != root)
                            expanded.insert(parent_dir);
                    }
                }
                notice = result.summary;
                string pending = exchange(pending_shell, {});
                if (!pending.empty() && pending != last_shell)
                    navigate(pending, {}, false, true);
                else
                    navigate(root);
                if ((!result.error.empty() || !result.conflicts.empty()) && gtk_widget_get_mapped(panel)) {
                    auto *body = pad(column(12), 16);
                    auto *title = result.error.empty() ? "File operation results" : "File operation stopped";
                    auto *win = dialog(parent(), title, 460, -1, body);
                    auto *msg = add(body, label(result.summary));
                    gtk_label_set_wrap(GTK_LABEL(msg), true);
                    gtk_label_set_ellipsize(GTK_LABEL(msg), PANGO_ELLIPSIZE_NONE);
                    if (!result.conflicts.empty()) {
                        auto *lines = column(4);
                        for (const auto &name : result.conflicts) {
                            auto *line = add(lines, label(name, "caption"));
                            gtk_label_set_ellipsize(GTK_LABEL(line), PANGO_ELLIPSIZE_MIDDLE);
                            gtk_widget_set_tooltip_text(line, name.c_str());
                        }
                        auto *view = add(body, scroll(lines));
                        gtk_widget_set_size_request(view, -1,
                                                    min(184, int(result.conflicts.size()) * 28 + 8));
                    }
                    if (!result.completed.empty() && !result.error.empty())
                        add(body, label("Earlier items were already processed.", "muted"));
                    auto *close = add(body, button("Close", [win] { gtk_window_destroy(win); }));
                    gtk_widget_set_halign(close, GTK_ALIGN_END);
                    gtk_window_present(win);
                }
            });
    }
    // Mutating actions are rechecked against the same view and file identities
    // after the user confirms. Never redirect a stale dialog to the new folder.
    void prompt(Operation op, Item parent_dir, vector<Item> sources = {}) {
        if (!ready() || !writable || !parent_dir.dir)
            return;
        const bool naming = op == Operation::NewFile || op == Operation::NewFolder || op == Operation::Rename;
        if ((op != Operation::NewFile && op != Operation::NewFolder) && sources.empty())
            return;
        const char *title = op == Operation::NewFile     ? "New file"
                            : op == Operation::NewFolder ? "New folder"
                            : op == Operation::Rename    ? "Rename"
                            : op == Operation::Trash     ? "Move to Trash"
                            : op == Operation::Copy      ? "Copy here"
                                                         : "Move here";
        auto *body = pad(column(12), 18);
        auto *win = dialog(parent(), title, 460, -1, body);
        auto folder_label = [body](const string &path) {
            auto *line = add(body, label(path, "caption"));
            gtk_label_set_ellipsize(GTK_LABEL(line), PANGO_ELLIPSIZE_MIDDLE);
            gtk_widget_set_tooltip_text(line, path.c_str());
        };
        if (op != Operation::Trash) {
            add(body, label(naming ? "Folder" : "Destination", "sidehead"));
            folder_label(parent_dir.path);
        }
        GtkWidget *field = nullptr;
        if (naming) {
            field = add(body, gtk_entry_new());
            gtk_widget_set_name(field, "file-name");
            gtk_entry_set_placeholder_text(GTK_ENTRY(field), "Name");
            if (op == Operation::Rename) {
                gtk_editable_set_text(GTK_EDITABLE(field), sources.front().name().c_str());
                gtk_editable_select_region(GTK_EDITABLE(field), 0, -1);
            }
        } else {
            string action = op == Operation::Trash  ? "Move to Trash"
                            : op == Operation::Copy ? "Copy"
                                                    : "Move";
            add(body, label(action + " · " + to_string(sources.size()) +
                            (sources.size() == 1 ? " item" : " items")));
            auto *lines = column();
            for (const auto &item : sources) {
                auto *path = add(lines, label(item.path, "caption"));
                gtk_label_set_ellipsize(GTK_LABEL(path), PANGO_ELLIPSIZE_MIDDLE);
                gtk_widget_set_tooltip_text(path, item.path.c_str());
            }
            auto *view = add(body, scroll(lines));
            gtk_widget_set_size_request(view, -1, min(180, int(sources.size()) * 28 + 8));
        }
        bool batch_paste = sources.size() > 1 && (op == Operation::Copy || op == Operation::Move);
        auto *hint =
            add(body, label(op == Operation::Trash ? "Includes all contents of selected folders."
                            : batch_paste ? "Existing names will be skipped. Other errors stop the batch."
                                          : "Existing files and folders will not be replaced.",
                            "muted"));
        gtk_label_set_wrap(GTK_LABEL(hint), true);
        gtk_label_set_ellipsize(GTK_LABEL(hint), PANGO_ELLIPSIZE_NONE);
        auto *buttons = add(body, row());
        gtk_widget_set_halign(buttons, GTK_ALIGN_END);
        auto *cancel = add(buttons, button("Cancel", [win] { gtk_window_destroy(win); }));
        auto confirm = [weak = weak_from_this(), win, field, op, parent_dir, sources, token = generation,
                        hint] {
            auto self = weak.lock();
            if (!self || !self->live(token)) {
                gtk_label_set_text(GTK_LABEL(hint), "Folder changed. Close this dialog and try again.");
                return;
            }
            vector<Request> jobs;
            auto request = [&](Item source, const string &name) {
                const string dest = op == Operation::Trash ? "" : (fs::path(parent_dir.path) / name).string();
                const auto &base = op == Operation::Trash
                                       ? self->loaded.at(fs::path(source.path).parent_path()).base
                                       : parent_dir;
                jobs.push_back({op, source.path, dest, source.device, source.inode, base.device, base.inode});
            };
            if (field) {
                string name = gtk_editable_get_text(GTK_EDITABLE(field));
                if (!single_name(name) || (op == Operation::Rename && sources.front().name() == name)) {
                    gtk_label_set_text(GTK_LABEL(hint),
                                       "Enter a new name without slashes or control characters.");
                    gtk_widget_grab_focus(field);
                    return;
                }
                request(sources.empty() ? Item{} : sources.front(), name);
            } else {
                set<string> names;
                for (const auto &source : sources) {
                    if (op != Operation::Trash && !names.insert(source.name()).second) {
                        gtk_label_set_text(GTK_LABEL(hint),
                                           "Several items have the same name. Paste separately.");
                        return;
                    }
                    request(source, source.name());
                }
            }
            self->submit(std::move(jobs));
            gtk_window_destroy(win);
            if (gtk_widget_get_mapped(self->panel))
                gtk_widget_grab_focus(self->location);
        };
        auto *ok = add(buttons, styled(button(title, confirm),
                                       op == Operation::Trash ? "destructive-action" : "suggested-action"));
        if (field)
            connect(field, "activate", confirm);
        gtk_window_present(win);
        gtk_widget_grab_focus(field ? field : op == Operation::Trash ? cancel : ok);
    }

    void stash(vector<Item> sources, bool moving) {
        if (!ready() || !writable || sources.empty())
            return;
        clipboard = top_level(std::move(sources));
        cut = moving;
        selected.clear();
        notice.clear();
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(multiple), false);
        render();
    }
    void paste(const Item &folder) {
        if (!clipboard.empty())
            prompt(cut ? Operation::Move : Operation::Copy, folder, clipboard);
    }
    vector<Item> targets(const Item &clicked) const {
        if (!selected.empty() && (clicked.path == root || ranges::find(selected, clicked) != selected.end()))
            return top_level(selected);
        if (clicked.path == root)
            return {};
        return {clicked};
    }
    // Unlike a move or deletion, text must name every selected row, including
    // children of selected directories. Preserve display order, not click order.
    vector<Item> path_targets(const Item &clicked) const {
        if (selected.empty() || (clicked.path != root && ranges::find(selected, clicked) == selected.end()))
            return {clicked};
        vector<Item> items;
        for (auto *row = gtk_widget_get_first_child(rows); row; row = gtk_widget_get_next_sibling(row)) {
            auto it = row_items.find(row);
            if (it != row_items.end() && ranges::find(selected, it->second) != selected.end())
                items.push_back(it->second);
        }
        return items;
    }
    void use_paths(const vector<Item> &items, FilePathInsert insert = {}) {
        if (items.empty() || items.size() > max_selected)
            return;
        checked(items, [this, items, insert = std::move(insert), request = ++path_request] {
            if (request != path_request)
                return;
            vector<string> paths;
            for (const auto &item : items)
                paths.push_back(item.path);
            if (insert) {
                if (!insert(paths))
                    return note("Cannot insert paths. Check the local shell and try again.", true);
                return note("Paths inserted. Press Esc to return to the terminal.");
            }
            string text;
            for (const auto &path : paths) {
                if (!text.empty())
                    text += '\n';
                text += path;
            }
            copy(panel, text);
            note(paths.size() == 1 ? "Path copied" : to_string(paths.size()) + " paths copied");
        });
    }
    void populate_menu(GtkWidget *popover, const Item &clicked) {
        if (!ready())
            return;
        auto *content = column(1);
        gtk_popover_set_child(GTK_POPOVER(popover), content);
        auto item = [&](const string &title, ui::Action action, bool enabled = true) {
            auto *b = add(content, styled(button(title,
                                                 [weak = weak_from_this(), popover,
                                                  action = std::move(action), token = generation] {
                                                     auto self = weak.lock();
                                                     gtk_popover_popdown(GTK_POPOVER(popover));
                                                     if (self && self->live(token))
                                                         action();
                                                 }),
                                          "flat"));
            gtk_widget_set_sensitive(b, enabled);
            gtk_label_set_xalign(GTK_LABEL(gtk_button_get_child(GTK_BUTTON(b))), 0);
        };
        auto divider = [&] { add(content, gtk_separator_new(GTK_ORIENTATION_HORIZONTAL)); };
        const bool top = clicked.path == root;
        auto selection = targets(clicked);
        const bool many = selection.size() > 1;
        const auto base = top ? clicked : loaded.at(fs::path(clicked.path).parent_path().string()).base;
        const Item folder = clicked.dir ? clicked : base;
        if (clicked.dir) {
            if (!top)
                item("Open folder",
                     [this, clicked] { checked(clicked, [this, clicked] { navigate(clicked.path); }); });
            if (open)
                item("Open terminal here", [this, clicked] {
                    checked(clicked, [launch = open, clicked] { launch(clicked.path); });
                });
        } else {
            if (edit && writable)
                item("Open in Vim", [this, clicked] {
                    checked(clicked, [launch = edit, clicked] { launch(clicked.path); });
                });
            item("Preview file", [this, clicked] {
                checked(clicked, [this, clicked] { preview_selected_file(parent(), clicked.path); });
            });
        }
        auto paths = path_targets(clicked);
        auto count = paths.size() == 1 ? "path" : to_string(paths.size()) + " paths";
        item("Copy " + count, [this, paths] { use_paths(paths); });
        if (!writable)
            return;
        if (capture_insert) {
            auto insert = capture_insert();
            item(
                "Insert " + count + " in terminal", [this, paths, insert] { use_paths(paths, insert); },
                bool(insert));
        }
        divider();
        item("New file…", [this, folder] { prompt(Operation::NewFile, folder); });
        item("New folder…", [this, folder] { prompt(Operation::NewFolder, folder); });
        if (!top && !many && !selection.empty() && selection.front() == clicked)
            item("Rename…", [this, clicked, base] { prompt(Operation::Rename, base, {clicked}); });
        divider();
        string suffix = many ? " " + to_string(selection.size()) + " items" : "";
        if (!selection.empty()) {
            item("Cut" + suffix, [this, selection] { stash(selection, true); });
            item("Copy" + suffix, [this, selection] { stash(selection, false); });
        }
        item("Paste here…", [this, folder] { paste(folder); }, !clipboard.empty());
        if (!clipboard.empty())
            item("Clear file clipboard", [this] {
                clipboard.clear();
                notice.clear();
                update();
            });
        if (!selection.empty()) {
            divider();
            item("Move" + suffix + " to Trash…",
                 [this, base, selection] { prompt(Operation::Trash, base, selection); });
        }
    }

    GtkWidget *menu_button(const Item &entry = {}) {
        auto *b = gtk_menu_button_new();
        gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(b), "view-more-symbolic");
        gtk_menu_button_set_has_frame(GTK_MENU_BUTTON(b), false);
        gtk_widget_set_tooltip_text(b, entry.path.empty() ? "Folder actions" : "File actions");
        // Most rows never open a menu. Create popovers only on demand.
        using Factory = function<void(GtkMenuButton *)>;
        auto create = new Factory([this, entry](GtkMenuButton *button) {
            auto *popover = gtk_popover_new();
            gtk_popover_set_has_arrow(GTK_POPOVER(popover), false);
            gtk_menu_button_set_popover(button, popover);
            connect(popover, "show", [this, popover, entry] {
                if (ready())
                    populate_menu(popover, entry.path.empty() ? loaded.at(root).base : entry);
            });
        });
        gtk_menu_button_set_create_popup_func(
            GTK_MENU_BUTTON(b),
            +[](GtkMenuButton *button, gpointer data) {
                auto build = *static_cast<Factory *>(data);
                build(button);
            },
            create, [](gpointer data) { delete static_cast<Factory *>(data); });
        return b;
    }

    void append(const Item &entry, int depth) {
        auto *line = add(rows, row(1));
        row_items.emplace(line, entry);
        gtk_widget_set_margin_start(line, min(52, depth * 12));
        auto *select = add(line, gtk_check_button_new());
        visible(select, gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(multiple)));
        gtk_check_button_set_active(GTK_CHECK_BUTTON(select),
                                    ranges::find(selected, entry) != selected.end());
        connect(select, "toggled", [this, entry, select] {
            ++path_request;
            if (gtk_check_button_get_active(GTK_CHECK_BUTTON(select))) {
                if (selected.size() >= max_selected) {
                    gtk_check_button_set_active(GTK_CHECK_BUTTON(select), false);
                    note("Select up to 128 items", true);
                    return;
                }
                selected.push_back(entry);
            } else
                erase(selected, entry);
            update();
        });
        string title = entry.name();
        if (entry.dir)
            title = (expanded.contains(entry.path) ? "▾  " : "▸  ") + title;
        auto *name = add(line, expand(styled(button(title,
                                                    [this, entry, select] {
                                                        if (!ready())
                                                            return;
                                                        if (gtk_widget_get_visible(select)) {
                                                            auto *check = GTK_CHECK_BUTTON(select);
                                                            gtk_check_button_set_active(
                                                                check, !gtk_check_button_get_active(check));
                                                        } else if (entry.dir)
                                                            expand_directory(entry);
                                                        else
                                                            checked(entry, [this, entry] { preview(entry); });
                                                    }),
                                             "flat")));
        styled(name, entry.dir ? "directory" : "file");
        gtk_widget_set_tooltip_text(name, entry.path.c_str());
        auto *text = GTK_LABEL(gtk_button_get_child(GTK_BUTTON(name)));
        gtk_label_set_xalign(text, 0);
        gtk_label_set_ellipsize(text, PANGO_ELLIPSIZE_MIDDLE);
        if (entry.dir && open) {
            auto *shell = add(line, icon("utilities-terminal-symbolic", "New shell here", [this, entry] {
                                  checked(entry, [launch = open, entry] { launch(entry.path); });
                              }));
            gtk_widget_set_focus_on_click(shell, false);
        }
        auto *menu = add(line, menu_button(entry));
        auto *click = gtk_gesture_click_new();
        gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), GDK_BUTTON_SECONDARY);
        gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(click), GTK_PHASE_CAPTURE);
        g_signal_connect_object(click, "pressed",
                                G_CALLBACK(+[](GtkGestureClick *gesture, int, double, double, GtkWidget *m) {
                                    gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
                                    gtk_widget_grab_focus(m);
                                    gtk_menu_button_popup(GTK_MENU_BUTTON(m));
                                }),
                                menu, G_CONNECT_DEFAULT);
        gtk_widget_add_controller(line, GTK_EVENT_CONTROLLER(click));
    }

    void render() {
        if (!loaded.contains(root))
            return;
        ++path_request;
        auto query = fold(gtk_editable_get_text(GTK_EDITABLE(filter)));
        bool paths = false;
        for (string prefix : {"path:", "路径：", "路径:"}) {
            if (query.starts_with(prefix)) {
                paths = true;
                query.erase(0, prefix.size());
                break;
            }
        }
        bool show = gtk_check_button_get_active(GTK_CHECK_BUTTON(hidden));
        vector<pair<Item, int>> entries;
        auto visit = [&](auto &&self, const string &dir, int depth) -> void {
            if (!loaded.contains(dir) || depth > 64)
                return;
            for (const auto &item : loaded.at(dir).entries) {
                if (!show && item.name().starts_with('.'))
                    continue;
                size_t before = entries.size();
                entries.emplace_back(item, depth);
                if (item.dir && (expanded.contains(item.path) || !query.empty())) {
                    if (!loaded.contains(item.path) && expanded.contains(item.path) && !navigating)
                        fetch(item);
                    self(self, item.path, depth + 1);
                }
                if (before + 1 == entries.size() && !query.empty()) {
                    auto target = paths ? fs::path(item.path).lexically_relative(root).string() : item.name();
                    if (fold(target).find(query) == string::npos)
                        entries.pop_back();
                }
            }
        };
        visit(visit, root, 0);
        // Never act on a selection that disappeared under a filter or collapse.
        erase_if(selected, [&](auto &item) {
            return ranges::none_of(entries, [&](auto &e) { return e.first == item; });
        });
        row_items.clear();
        clear(rows);
        for (auto &[entry, depth] : entries)
            append(entry, depth);
        if (entries.empty())
            add(rows, pad(label(query.empty() ? "No visible files" : "No matching files", "muted"), 6));
        update();
    }

    void install_keys(GtkWidget *widget) {
        auto *keys = gtk_event_controller_key_new();
        gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
        g_signal_connect_object(
            keys, "key-pressed",
            G_CALLBACK(+[](GtkEventControllerKey *controller, guint key, guint, GdkModifierType mods,
                           GtkWidget *panel) -> gboolean {
                auto *holder = static_cast<shared_ptr<Tree> *>(g_object_get_data(G_OBJECT(panel), tree_key));
                auto *target = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(controller));
                return holder && (target == panel || target == (*holder)->parents) &&
                       (*holder)->key(key, mods);
            }),
            panel, G_CONNECT_DEFAULT);
        gtk_widget_add_controller(widget, keys);
    }

    bool key(guint value, GdkModifierType state) {
        auto mods = state & gtk_accelerator_get_default_mod_mask();
        auto key = gdk_keyval_to_lower(value);
        if (parents) {
            if (mods != GDK_ALT_MASK ||
                (key != GDK_KEY_Left && key != GDK_KEY_Right && key != GDK_KEY_Up && key != GDK_KEY_Home))
                return false; // Let the popover own its navigation and editing keys.
            gtk_popover_popdown(GTK_POPOVER(parents));
        }
        if (mods == GDK_ALT_MASK && key == GDK_KEY_Down)
            show_parents();
        else if (mods == GDK_ALT_MASK && (key == GDK_KEY_Left || key == GDK_KEY_Right))
            move_history(key == GDK_KEY_Right);
        else if (mods == GDK_ALT_MASK && key == GDK_KEY_Up)
            navigate(fs::path(root).parent_path());
        else if (mods == GDK_ALT_MASK && key == GDK_KEY_Home)
            navigate(g_get_home_dir());
        else if (mods == GDK_CONTROL_MASK && key == GDK_KEY_l) {
            gtk_widget_grab_focus(location);
            gtk_editable_select_region(GTK_EDITABLE(location), 0, -1);
        } else if (mods == (GDK_CONTROL_MASK | GDK_SHIFT_MASK) && key == GDK_KEY_n && ready() && writable) {
            prompt(Operation::NewFolder, loaded.at(root).base);
        } else if (!mods && key == GDK_KEY_F5) {
            notice.clear();
            navigate(root);
        } else {
            auto *focus = gtk_window_get_focus(parent());
            if (!focus || !ready() || !writable || gtk_widget_get_ancestor(focus, GTK_TYPE_ENTRY))
                return false;
            Item clicked = loaded.at(root).base;
            for (auto &[row, item] : row_items)
                if (focus == row || gtk_widget_is_ancestor(focus, row))
                    clicked = item;
            auto list = targets(clicked);
            if (mods == GDK_CONTROL_MASK && key == GDK_KEY_v)
                paste(clicked.dir ? clicked : loaded.at(fs::path(clicked.path).parent_path()).base);
            else if (list.empty())
                return false;
            else if (mods == GDK_CONTROL_MASK && (key == GDK_KEY_c || key == GDK_KEY_x))
                stash(list, key == GDK_KEY_x);
            else if (!mods && key == GDK_KEY_F2 && list.size() == 1)
                prompt(Operation::Rename, loaded.at(fs::path(list.front().path).parent_path()).base, list);
            else if (!mods && key == GDK_KEY_Delete)
                prompt(Operation::Trash, loaded.at(root).base, list);
            else
                return false;
        }
        return true;
    }

    bool drop(GdkFileList *list, double x, double y) {
        if (!writable || !ready() || !list)
            return false;
        Item dest = loaded.at(root).base;
        auto *hit = gtk_widget_pick(panel, x, y, GTK_PICK_DEFAULT);
        for (auto *w = hit; w && w != panel; w = gtk_widget_get_parent(w)) {
            if (auto found = row_items.find(w); found != row_items.end()) {
                const auto &item = found->second;
                dest = item.dir ? item : loaded.at(fs::path(item.path).parent_path()).base;
                break;
            }
        }
        set<string> paths;
        for (auto *node = gdk_file_list_get_files(list); node; node = node->next) {
            auto *file = G_FILE(node->data);
            g_autofree char *path = g_file_get_path(file);
            if (!path || !g_file_is_native(file) || !valid_path(path) || string_view(path) == "/" ||
                paths.size() >= max_selected) {
                note("Drop up to 128 local files or folders.", true);
                return false;
            }
            paths.insert(path);
        }
        if (paths.empty())
            return false;
        // Negotiate COPY only. A drop never permits the source to remove the
        // originals, and no file content is read until the user confirms.
        note("Checking dropped items…");
        background<vector<Item>>(
            panel,
            [paths = std::move(paths)] {
                vector<Item> items;
                for (auto &path : paths) {
                    Fd handle{lookup(path)};
                    struct stat st{};
                    if (fstat(handle.fd, &st) || (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode)))
                        return vector<Item>{};
                    items.push_back({path, S_ISDIR(st.st_mode), st.st_dev, st.st_ino});
                }
                return top_level(std::move(items));
            },
            [this, dest, token = generation](vector<Item> items) {
                if (!live(token))
                    return;
                update();
                if (items.empty())
                    return note("Choose local files and folders without symbolic links.", true);
                prompt(Operation::Copy, dest, std::move(items));
            });
        return true;
    }

    void install_drop() {
        auto *target = gtk_drop_target_new(GDK_TYPE_FILE_LIST, GDK_ACTION_COPY);
        g_signal_connect(
            target, "drop",
            G_CALLBACK(+[](GtkDropTarget *, const GValue *value, double x, double y, Tree *s) -> gboolean {
                return s->drop(static_cast<GdkFileList *>(g_value_get_boxed(value)), x, y);
            }),
            this);
        gtk_widget_add_controller(panel, GTK_EVENT_CONTROLLER(target));
    }

    void build(const string &directory) {
        panel = pad(styled(column(6), "file-tree"), 8);
        tools = add(panel, row(0));
        auto tool = [this](const char *image, const char *tip, ui::Action action) {
            return add(tools, expand(icon(image, tip, std::move(action))));
        };
        back = tool("go-previous-symbolic", "Back · Alt+Left", [this] { move_history(false); });
        forward = tool("go-next-symbolic", "Forward · Alt+Right", [this] { move_history(true); });
        up = tool("go-up-symbolic", "Up · Alt+Up", [this] { navigate(fs::path(root).parent_path()); });
        tool("go-home-symbolic", "Home · Alt+Home", [this] { navigate(g_get_home_dir()); });
        if (current)
            tool("folder-symbolic", "Current terminal directory", [this] { navigate(current()); });
        tool("view-refresh-symbolic", "Refresh · F5", [this] {
            notice.clear();
            navigate(root);
        });
        auto *path = add(panel, row(3));
        location = add(path, expand(gtk_entry_new()));
        gtk_widget_set_name(location, "file-location");
        gtk_editable_set_width_chars(GTK_EDITABLE(location), 8);
        gtk_entry_set_placeholder_text(GTK_ENTRY(location), "Local path · Ctrl+L");
        gtk_entry_set_icon_from_icon_name(GTK_ENTRY(location), GTK_ENTRY_ICON_SECONDARY, "pan-down-symbolic");
        gtk_entry_set_icon_tooltip_text(GTK_ENTRY(location), GTK_ENTRY_ICON_SECONDARY,
                                        "Parent folders · Alt+Down");
        g_signal_connect(location, "icon-press",
                         G_CALLBACK(+[](GtkEntry *, GtkEntryIconPosition icon, Tree *tree) {
                             if (icon == GTK_ENTRY_ICON_SECONDARY)
                                 tree->show_parents();
                         }),
                         this);
        connect(location, "activate",
                [this] { navigate(gtk_editable_get_text(GTK_EDITABLE(location)), {}, true); });
        root_menu = add(path, menu_button());
        filter = add(panel, gtk_entry_new());
        gtk_widget_set_name(filter, "file-filter");
        gtk_entry_set_icon_from_icon_name(GTK_ENTRY(filter), GTK_ENTRY_ICON_PRIMARY, "edit-find-symbolic");
        gtk_entry_set_placeholder_text(GTK_ENTRY(filter), "Filter files or path:…");
        gtk_editable_set_width_chars(GTK_EDITABLE(filter), 8);
        auto *bar = add(panel, row(4));
        hidden = add(bar, expand(gtk_check_button_new_with_label("Hidden")));
        actions = add(bar, row(3));
        multiple = add(actions, gtk_toggle_button_new_with_label("Select"));
        paste_button = add(actions, icon("edit-paste-symbolic", "Paste in current folder", [this] {
                               if (ready())
                                   paste(loaded.at(root).base);
                           }));
        connect(multiple, "toggled", [this] {
            if (!gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(multiple)))
                selected.clear();
            for (auto &[line, item] : row_items)
                visible(gtk_widget_get_first_child(line),
                        gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(multiple)));
            if (selected.empty())
                for (auto &[line, item] : row_items)
                    gtk_check_button_set_active(GTK_CHECK_BUTTON(gtk_widget_get_first_child(line)), false);
            update();
        });
        rows = column(0);
        add(panel, scroll(rows));
        status = add(panel, label("", "caption"));
        gtk_widget_set_name(status, "file-status");
        connect(hidden, "toggled", [this] {
            notice.clear();
            render();
        });
        connect(filter, "changed", [this] {
            notice.clear();
            render();
        });
        install_keys(panel);
        if (writable)
            install_drop();
        navigate(directory, {}, false, true);
    }
};
} // namespace

GtkWidget *files_panel(const string &directory, function<void(string)> open_directory,
                       function<bool(string)> open_notebook, function<string()> current_directory,
                       bool writable, function<void(string)> edit_file,
                       function<FilePathInsert()> capture_insert) {
    auto tree = make_shared<Tree>();
    tree->open = std::move(open_directory);
    tree->edit = std::move(edit_file);
    tree->open_notebook = std::move(open_notebook);
    tree->current = std::move(current_directory);
    tree->capture_insert = std::move(capture_insert);
    tree->writable = writable;
    tree->build(directory);
    g_object_set_data_full(G_OBJECT(tree->panel), tree_key, new shared_ptr<Tree>(tree),
                           [](gpointer data) { delete static_cast<shared_ptr<Tree> *>(data); });
    return tree->panel;
}

void focus_file_location(GtkWidget *panel) {
    auto *holder = static_cast<shared_ptr<Tree> *>(g_object_get_data(G_OBJECT(panel), tree_key));
    if (!holder)
        return;
    auto *location = (**holder).location;
    gtk_widget_grab_focus(location);
    gtk_editable_select_region(GTK_EDITABLE(location), 0, -1);
}

void follow_files(GtkWidget *panel, const string &cwd) {
    auto *holder = static_cast<shared_ptr<Tree> *>(g_object_get_data(G_OBJECT(panel), tree_key));
    if (!holder)
        return;
    (**holder).follow_shell(cwd);
}
} // namespace temper
