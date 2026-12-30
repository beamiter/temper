#include "git_changes.hpp"
#include "file_access.hpp"
#include "ui.hpp"

#include <algorithm>
#include <cerrno>
#include <git2.h>
#include <optional>
#include <stdexcept>
#include <sys/stat.h>

namespace temper {
namespace git_view {
namespace {
using namespace std;
constexpr size_t side_limit = 1024 * 1024;
constexpr auto changed = "This file changed since the status scan. Refresh and select it again.";

bool relative(const string &path) {
    if (path.empty() || path.size() > 4096 || path.starts_with('/') || !local::valid_path("/" + path))
        return false;
    for (const auto &part : local::fs::path(path))
        if (part.empty() || part == "." || part == ".git")
            return false;
    return true;
}

// Each worker owns its repository and status list. Do not update the index
// stat cache, follow submodules or invoke git, hooks or external diff drivers.
struct Scan {
    git_repository *repo{};
    git_status_list *list{};
    string root;
    bool ready = git_libgit2_init() >= 0;
    ~Scan() {
        if (ready) {
            git_status_list_free(list);
            git_repository_free(repo);
            git_libgit2_shutdown();
        }
    }

    void load(const string &cwd, string path = {}) {
        if (!ready || cwd.size() > 16384 || !local::valid_path(cwd) ||
            git_repository_open_ext(&repo, cwd.c_str(), path.empty() ? 0 : GIT_REPOSITORY_OPEN_NO_SEARCH,
                                    nullptr) < 0 ||
            git_repository_is_bare(repo) || !git_repository_workdir(repo))
            throw runtime_error("No readable Git working tree here.");
        root = git_repository_workdir(repo);
        if (!local::valid_path(root) || (!path.empty() && root != cwd))
            throw runtime_error("The working tree is unavailable. Refresh to try again.");
        git_status_options opts{};
        git_status_options_init(&opts, GIT_STATUS_OPTIONS_VERSION);
        opts.flags = GIT_STATUS_OPT_INCLUDE_UNTRACKED | GIT_STATUS_OPT_RECURSE_UNTRACKED_DIRS |
                     GIT_STATUS_OPT_INCLUDE_UNREADABLE | GIT_STATUS_OPT_EXCLUDE_SUBMODULES |
                     GIT_STATUS_OPT_SORT_CASE_SENSITIVELY | GIT_STATUS_OPT_DISABLE_PATHSPEC_MATCH;
        char *literal = path.data();
        if (!path.empty())
            opts.pathspec = {&literal, 1};
        if (git_status_list_new(&list, repo, &opts) < 0)
            throw runtime_error("Could not read Git status. Check access and refresh.");
    }

    string head() const {
        git_reference *ref = nullptr;
        if (git_reference_lookup(&ref, repo, "HEAD") < 0)
            return {};
        unique_ptr<git_reference, decltype(&git_reference_free)> owner(ref, git_reference_free);
        if (auto *name = git_reference_symbolic_target(ref)) {
            string branch(name);
            if (branch.starts_with("refs/heads/") && relative(branch))
                return branch.substr(11);
        } else if (auto *id = git_reference_target(ref)) {
            char short_id[9]{};
            return string("Detached  ") + git_oid_tostr(short_id, sizeof short_id, id);
        }
        return {};
    }

    // A path with both staged and unstaged edits gets two distinct rows.
    void each(auto visit) const {
        for (size_t i = 0; i < git_status_list_entrycount(list); ++i) {
            auto *e = git_status_byindex(list, i);
            if (!e)
                continue;
            auto row = [&](Area area, const git_diff_delta *d) {
                if (!d)
                    return true;
                auto *name = d->new_file.path ? d->new_file.path : d->old_file.path;
                char code = d->status == GIT_DELTA_ADDED                                  ? 'A'
                            : d->status == GIT_DELTA_DELETED                              ? 'D'
                            : d->status == GIT_DELTA_TYPECHANGE                           ? 'T'
                            : d->status == GIT_DELTA_UNTRACKED                            ? '?'
                            : d->status == GIT_DELTA_UNREADABLE || area == Area::conflict ? '!'
                                                                                          : 'M';
                return visit(File{area, name ? name : "", code}, d);
            };
            if (e->status & GIT_STATUS_CONFLICTED) {
                if (!row(Area::conflict, e->index_to_workdir ? e->index_to_workdir : e->head_to_index))
                    return;
                continue;
            }
            if (!row(Area::staged, e->head_to_index) ||
                !row(e->status & GIT_STATUS_WT_NEW ? Area::untracked : Area::unstaged, e->index_to_workdir))
                return;
        }
    }
};

void check_size(size_t size) {
    if (size > side_limit)
        throw runtime_error("Preview limited to 1 MiB per side.");
}

string blob(git_repository *repo, const git_diff_file &file) {
    git_odb *raw = nullptr;
    if (git_oid_is_zero(&file.id) || git_repository_odb(&raw, repo) < 0)
        throw runtime_error(changed);
    unique_ptr<git_odb, decltype(&git_odb_free)> db(raw, git_odb_free);
    size_t size = 0;
    git_object_t type{};
    if (git_odb_read_header(&size, &type, raw, &file.id) < 0 || type != GIT_OBJECT_BLOB)
        throw runtime_error("Git object is unavailable locally.");
    check_size(size);
    git_odb_object *obj = nullptr;
    if (git_odb_read(&obj, raw, &file.id) < 0)
        throw runtime_error("Could not read the Git object.");
    unique_ptr<git_odb_object, decltype(&git_odb_object_free)> body(obj, git_odb_object_free);
    if (git_odb_object_size(obj) != size || git_odb_object_type(obj) != type)
        throw runtime_error(changed);
    return size ? string(static_cast<const char *>(git_odb_object_data(obj)), size) : string{};
}

// Pin each component without following links. Never open a FIFO or device,
// even if the working file is replaced between status and selection.
string working_file(const string &path) {
    local::Fd pinned{local::lookup(path)};
    struct stat st{};
    if (pinned.fd < 0 || fstat(pinned.fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 0)
        throw runtime_error("Only regular working files can be previewed.");
    check_size(st.st_size);
    local::Fd fd{open(("/proc/self/fd/" + to_string(pinned.fd)).c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC)};
    if (fd.fd < 0)
        throw runtime_error("Cannot read the working file.");
    string data(st.st_size + 1, 0);
    size_t offset = 0;
    while (offset < data.size()) {
        auto n = read(fd.fd, data.data() + offset, data.size() - offset);
        if (n == 0)
            break;
        if (n < 0) {
            if (errno == EINTR)
                continue;
            throw runtime_error("Cannot read the working file.");
        }
        offset += n;
    }
    struct stat end{};
    if (offset != size_t(st.st_size) || fstat(fd.fd, &end) || end.st_size != st.st_size ||
        end.st_mtim.tv_sec != st.st_mtim.tv_sec || end.st_mtim.tv_nsec != st.st_mtim.tv_nsec)
        throw runtime_error(changed);
    data.resize(offset);
    return data;
}

string display_line(const git_diff_line &line) {
    if (line.origin != ' ' && line.origin != '+' && line.origin != '-')
        return "\\ No newline at end of file\n";
    string result(1, line.origin);
    const auto *end = line.content + line.content_len;
    if (line.content_len && end[-1] == '\n')
        --end;
    for (auto *p = line.content; p < end; p = g_utf8_next_char(p)) {
        auto c = g_utf8_get_char(p);
        if (c != '\t' && local::unsafe(c)) {
            char escaped[16]{};
            g_snprintf(escaped, sizeof escaped, "\\u{%04X}", unsigned(c));
            result += escaped;
        } else {
            result.append(p, g_utf8_next_char(p) - p);
        }
    }
    return result + "\n";
}

Preview difference(const string &before, const string &after) {
    for (auto *text : {&before, &after}) {
        if (!g_utf8_validate(text->data(), text->size(), nullptr) ||
            git_blob_data_is_binary(text->data(), text->size()))
            throw runtime_error("Binary or non-UTF-8 file. No text preview.");
        if (count(text->begin(), text->end(), '\n') > 65536)
            throw runtime_error("Too many lines for a text preview.");
    }
    git_patch *patch = nullptr;
    if (git_patch_from_buffers(&patch, before.data(), before.size(), nullptr, after.data(), after.size(),
                               nullptr, nullptr) < 0 ||
        !patch)
        throw runtime_error("Could not compute a text diff.");
    unique_ptr<git_patch, decltype(&git_patch_free)> owner(patch, git_patch_free);
    Preview out;
    constexpr auto limited = "Partial preview. Display limit reached.";
    int line_number = 0;
    for (size_t i = 0; i < git_patch_num_hunks(patch); ++i) {
        const git_diff_hunk *h = nullptr;
        size_t lines = 0;
        if (git_patch_get_hunk(&h, &lines, patch, i) < 0)
            throw runtime_error("Could not read a diff hunk.");
        if (i >= 256 || line_number >= 4000 || out.text.size() >= 256 * 1024) {
            out.notice = limited;
            break;
        }
        out.hunks.push_back(line_number++);
        out.text += "@@ -" + to_string(h->old_start) + "," + to_string(h->old_lines) + " +" +
                    to_string(h->new_start) + "," + to_string(h->new_lines) + " @@\n";
        for (size_t j = 0; j < lines; ++j) {
            const git_diff_line *line = nullptr;
            if (git_patch_get_line_in_hunk(&line, patch, i, j) < 0)
                throw runtime_error("Could not read a diff line.");
            if (line->content_len > 4096 || line_number >= 4000 || out.text.size() >= 256 * 1024) {
                out.notice = limited;
                return out;
            }
            out.text += display_line(*line);
            ++line_number;
            out.added += line->origin == '+';
            out.removed += line->origin == '-';
        }
    }
    if (out.hunks.empty())
        out.notice = "No text changes. The file may be empty or only its mode changed.";
    return out;
}
} // namespace

Status status(const string &cwd) {
    Status out;
    try {
        Scan scan;
        scan.load(cwd);
        out.root = scan.root;
        out.head = scan.head();
        size_t bytes = 0;
        scan.each([&](File file, const git_diff_delta *) {
            if (!relative(file.path)) {
                out.notice = "Some paths cannot be displayed.";
                return true;
            }
            if (out.files.size() >= 2000 || (bytes += file.path.size()) > 1024 * 1024) {
                out.notice = "Partial results. File list limit reached.";
                return false;
            }
            out.files.push_back(std::move(file));
            return true;
        });
        ranges::sort(out.files,
                     [](const File &a, const File &b) { return tie(a.area, a.path) < tie(b.area, b.path); });
        if (out.files.empty() && out.notice.empty())
            out.notice = "No file changes found.";
    } catch (const runtime_error &e) {
        out.notice = e.what();
    }
    return out;
}

Preview preview(const string &root, const string &head, const File &file) {
    try {
        if (!relative(file.path))
            throw runtime_error("Invalid repository path.");
        if (file.area == Area::conflict)
            throw runtime_error("Unresolved conflict. A two-sided diff is unavailable.");
        Scan scan;
        scan.load(root, file.path);
        if (scan.head() != head)
            throw runtime_error("Git branch changed. Refresh the list before reviewing changes.");
        const git_diff_delta *match = nullptr;
        scan.each([&](const File &candidate, const git_diff_delta *d) {
            if (file == candidate)
                match = d;
            return !match;
        });
        if (!match)
            throw runtime_error(changed);
        for (auto *side : {&match->old_file, &match->new_file})
            if (side->mode == GIT_FILEMODE_LINK || side->mode == GIT_FILEMODE_COMMIT ||
                side->mode == GIT_FILEMODE_TREE || file.change == '!')
                throw runtime_error("Only regular files can be previewed.");
        string before, after;
        if (file.area != Area::untracked && file.change != 'A')
            before = blob(scan.repo, match->old_file);
        if (file.change != 'D')
            after = file.area == Area::staged ? blob(scan.repo, match->new_file)
                                              : working_file((local::fs::path(root) / file.path).string());
        return difference(before, after);
    } catch (const runtime_error &e) {
        Preview out;
        out.notice = e.what();
        return out;
    }
}
} // namespace git_view

namespace {
using namespace std;
using namespace ui;
using namespace git_view;

const char *area_name(Area area) {
    switch (area) {
    case Area::staged:
        return "Staged";
    case Area::unstaged:
        return "Unstaged";
    case Area::untracked:
        return "Untracked";
    default:
        return "Conflicts";
    }
}

void caption(GtkWidget *w, const string &text) {
    gtk_label_set_text(GTK_LABEL(w), text.c_str());
    gtk_widget_set_tooltip_text(w, text.empty() ? nullptr : text.c_str());
}

struct Changes : enable_shared_from_this<Changes> {
    string cwd;
    GtkWidget *panel{}, *repo{}, *refresh{}, *filter{}, *list{}, *count{}, *note{}, *title{}, *summary{},
        *prev{}, *next{}, *position{};
    GtkTextView *view{};
    GtkTextBuffer *buffer{};
    Status files;
    vector<pair<size_t, GtkWidget *>> rows;
    optional<File> selected;
    vector<int> hunks;
    int current = 0;
    unsigned revision = 0, rendered = 0;
    bool busy = false;

    void jump(int index) {
        if (index >= 0 && index < int(hunks.size())) {
            current = index;
            GtkTextIter at;
            gtk_text_buffer_get_iter_at_line(buffer, &at, hunks[index]);
            gtk_text_buffer_place_cursor(buffer, &at);
            gtk_text_view_scroll_to_mark(view, gtk_text_buffer_get_insert(buffer), 0, true, 0, 0);
        }
        string page =
            hunks.empty() ? "No hunks" : "Hunk " + to_string(current + 1) + " / " + to_string(hunks.size());
        gtk_label_set_text(GTK_LABEL(position), page.c_str());
        gtk_widget_set_sensitive(prev, !hunks.empty() && current > 0);
        gtk_widget_set_sensitive(next, current + 1 < int(hunks.size()));
    }

    void show(Preview patch) {
        gtk_text_buffer_set_text(buffer, patch.text.data(), patch.text.size());
        // Apply tags in runs, so a large addition stays a single GTK range.
        GtkTextIter line;
        gtk_text_buffer_get_start_iter(buffer, &line);
        while (!gtk_text_iter_is_end(&line)) {
            auto first = gtk_text_iter_get_char(&line);
            auto begin = line;
            while (gtk_text_iter_forward_line(&line) && gtk_text_iter_get_char(&line) == first) {
            }
            const char *tag = first == '+'   ? "add"
                              : first == '-' ? "remove"
                              : first == '@' ? "hunk"
                                             : nullptr;
            if (tag)
                gtk_text_buffer_apply_tag_by_name(buffer, tag, &begin, &line);
        }
        hunks = std::move(patch.hunks);
        current = 0;
        jump(0);
        string stats = hunks.empty() ? "" : "+" + to_string(patch.added) + "   −" + to_string(patch.removed);
        if (!patch.notice.empty())
            stats += (stats.empty() ? "" : "    ") + patch.notice;
        caption(summary, stats);
    }

    void request() {
        ++revision;
        if (!busy)
            start();
    }

    void select(size_t index) {
        if (index >= files.files.size())
            return;
        selected = files.files[index];
        for (auto [id, button] : rows) {
            if (index == id)
                gtk_widget_add_css_class(button, "tab-active");
            else
                gtk_widget_remove_css_class(button, "tab-active");
        }
        caption(title, string(area_name(selected->area)) + "   ·   " + selected->path);
        show(Preview{});
        caption(summary, "Computing diff…");
        request();
    }

    void render() {
        ++rendered;
        rows.clear();
        clear(list);
        auto query = local::fold(gtk_editable_get_text(GTK_EDITABLE(filter)));
        optional<Area> section;
        size_t found = 0;
        for (size_t i = 0; i < files.files.size(); ++i) {
            const auto &file = files.files[i];
            if (!query.empty() && local::fold(file.path).find(query) == string::npos)
                continue;
            if (++found > 150)
                continue;
            if (section != file.area) {
                section = file.area;
                add(list, pad(label(area_name(*section), "caption"), 6));
            }
            auto *row =
                add(list, styled(button("",
                                        [weak = weak_from_this(), i, stamp = rendered] {
                                            if (auto self = weak.lock(); self && self->rendered == stamp)
                                                self->select(i);
                                        }),
                                 "flat"));
            auto *content = ui::row(8);
            add(content,
                label(string(1, file.change), file.change == 'D' || file.change == '!'   ? "bad"
                                              : file.change == 'A' || file.change == '?' ? "good"
                                                                                         : "caption"));
            auto *path = add(content, expand(label(file.path)));
            gtk_label_set_ellipsize(GTK_LABEL(path), PANGO_ELLIPSIZE_START);
            gtk_button_set_child(GTK_BUTTON(row), content);
            gtk_widget_set_tooltip_text(row, file.path.c_str());
            if (selected == file)
                gtk_widget_add_css_class(row, "tab-active");
            rows.emplace_back(i, row);
        }
        caption(count, found > rows.size() ? "Showing 150 of " + to_string(found) + " · Filter to narrow"
                                           : to_string(found) + (found == 1 ? " change" : " changes"));
    }

    void show(Status result) {
        files = std::move(result);
        caption(repo, (files.head.empty() ? "" : files.head + "    ·    ") + files.root);
        caption(note,
                files.notice.empty()
                    ? "Staged compares HEAD to the index. Unstaged shows raw working files against the index."
                    : files.notice);
        caption(title, files.files.empty() ? files.notice : "Select a file to view its changes");
        gtk_widget_set_sensitive(refresh, true);
        gtk_widget_set_sensitive(filter, true);
        render();
        gtk_widget_grab_focus(filter);
    }

    // One disk operation at a time. Rapid selections keep only the latest
    // target. No task owns a widget or delivers results to a detached dialog.
    void start() {
        busy = true;
        auto done = [weak = weak_from_this(), stamp = revision](auto value) {
            auto self = weak.lock();
            if (!self || !gtk_widget_get_root(self->panel))
                return;
            self->busy = false;
            if (stamp == self->revision)
                self->show(std::move(value));
            else
                self->start();
        };
        if (selected)
            local::background<Preview>(
                panel,
                [root = files.root, head = files.head, file = *selected] {
                    return preview(root, head, file);
                },
                done);
        else
            local::background<Status>(panel, [dir = cwd] { return git_view::status(dir); }, done);
    }

    void reload() {
        if (!gtk_widget_get_sensitive(refresh))
            return;
        selected.reset();
        files = {};
        render();
        show(Preview{});
        caption(title, "Reading Git status…");
        caption(repo, "");
        caption(note, "");
        gtk_widget_set_sensitive(refresh, false);
        gtk_widget_set_sensitive(filter, false);
        request();
    }
};
} // namespace

void git_changes(GtkWindow *parent, const string &cwd) {
    if (!parent || cwd.empty())
        return;
    auto state = make_shared<Changes>();
    state->cwd = cwd;
    auto *panel = state->panel = pad(column(10), 14);
    auto *window = dialog(parent, "Git changes", 980, 630, panel);
    auto *header = add(panel, row(12));
    add(header, label("Read only", "caption"));
    state->repo = add(header, expand(label("")));
    state->refresh = add(header, button("Refresh", [state] { state->reload(); }, "Refresh Git status (F5)"));
    auto *split = GTK_PANED(add(panel, expand(gtk_paned_new(GTK_ORIENTATION_HORIZONTAL), true)));
    auto *left = pad(column(), 4);
    gtk_paned_set_start_child(split, left);
    gtk_paned_set_resize_start_child(split, false);
    gtk_paned_set_position(split, 310);
    state->filter = add(left, gtk_entry_new());
    gtk_entry_set_placeholder_text(GTK_ENTRY(state->filter), "Filter paths · Enter to preview");
    gtk_entry_set_max_length(GTK_ENTRY(state->filter), 256);
    state->list = column(1);
    add(left, scroll(state->list));
    state->count = add(left, label("", "caption"));
    auto *right = pad(column(8), 6);
    gtk_paned_set_end_child(split, right);
    state->title = add(right, label(""));
    auto *bar = add(right, row());
    state->summary = add(bar, expand(label("", "caption")));
    state->prev = add(bar, icon("go-up-symbolic", "Previous hunk (Shift+F7)",
                                [state] { state->jump(state->current - 1); }));
    state->position = add(bar, label("", "caption"));
    gtk_label_set_ellipsize(GTK_LABEL(state->position), PANGO_ELLIPSIZE_NONE);
    state->next =
        add(bar, icon("go-down-symbolic", "Next hunk (F7)", [state] { state->jump(state->current + 1); }));
    auto *view = state->view = GTK_TEXT_VIEW(gtk_text_view_new());
    gtk_text_view_set_editable(view, false);
    gtk_text_view_set_cursor_visible(view, false);
    gtk_text_view_set_monospace(view, true);
    gtk_text_view_set_left_margin(view, 10);
    gtk_text_view_set_top_margin(view, 8);
    gtk_text_view_set_bottom_margin(view, 8);
    auto *buffer = state->buffer = gtk_text_view_get_buffer(view);
    gtk_text_buffer_create_tag(buffer, "add", "foreground", "#90d9ad", nullptr);
    gtk_text_buffer_create_tag(buffer, "remove", "foreground", "#ff978c", nullptr);
    gtk_text_buffer_create_tag(buffer, "hunk", "foreground", "#8cc4ff", "weight", PANGO_WEIGHT_BOLD, nullptr);
    auto *scroller = add(right, scroll(GTK_WIDGET(view)));
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    state->note = add(panel, label("", "caption"));

    connect(state->filter, "changed", [state] { state->render(); });
    connect(state->filter, "activate", [state] {
        if (!state->rows.empty())
            state->select(state->rows.front().first);
    });
    auto *keys = gtk_event_controller_key_new();
    g_signal_connect(keys, "key-pressed",
                     G_CALLBACK(+[](GtkEventControllerKey *, guint key, guint, GdkModifierType mods,
                                    gpointer data) -> gboolean {
                         auto *self = static_cast<Changes *>(data);
                         mods = GdkModifierType(mods & gtk_accelerator_get_default_mod_mask());
                         if (key == GDK_KEY_F5 && !mods)
                             self->reload();
                         else if (key == GDK_KEY_F7 && (!mods || mods == GDK_SHIFT_MASK))
                             self->jump(self->current + (mods ? -1 : 1));
                         else
                             return false;
                         return true;
                     }),
                     state.get());
    gtk_widget_add_controller(GTK_WIDGET(window), keys);
    state->reload();
    gtk_window_present(window);
}
} // namespace temper
