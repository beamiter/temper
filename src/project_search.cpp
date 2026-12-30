#include "project_search.hpp"
#include "file_access.hpp"
#include "ui.hpp"
#include "vim_git_ui.hpp"
#include "vim_inspect.hpp"
#include "vim_peek.hpp"
#include "vim_position.hpp"
#include "vim_related.hpp"
#include "vim_symbols.hpp"

#include <algorithm>
#include <cerrno>
#include <fnmatch.h>
#include <git2.h>
#include <set>
#include <sys/stat.h>

namespace temper::project_search {
namespace {
using namespace std;
namespace fs = std::filesystem;

bool regular(const local::Fd &file, struct stat &st) {
    return file.fd >= 0 && !fstat(file.fd, &st) && S_ISREG(st.st_mode);
}

// libgit2 opens ignore files itself. Don't let a FIFO or symlink here
// bypass the regular-file checks used for project text.
bool safe_rules(const fs::path &file) {
    struct stat st{};
    if (lstat(file.c_str(), &st))
        return errno == ENOENT;
    return S_ISREG(st.st_mode) && st.st_size <= 256 * 1024;
}

struct Ignore {
    bool ready = false;
    git_repository *repo{};
    ~Ignore() {
        if (ready) {
            git_repository_free(repo);
            git_libgit2_shutdown();
        }
    }
    bool load(const string &root) {
        ready = git_libgit2_init() >= 0;
        if (!ready)
            return false;
        int rc = git_repository_open_ext(&repo, root.c_str(), 0, nullptr);
        if (rc == GIT_ENOTFOUND)
            return true;
        if (rc || !git_repository_workdir(repo))
            return false;
        fs::path dir = git_repository_workdir(repo);
        auto relative = fs::path(root).lexically_relative(dir);
        if (relative.empty() || *relative.begin() == ".." || !safe_rules(dir / ".gitignore") ||
            !safe_rules(fs::path(git_repository_commondir(repo)) / "info/exclude"))
            return false;
        for (const auto &part : relative) {
            dir /= part;
            if (!safe_rules(dir / ".gitignore"))
                return false;
        }
        return true;
    }
    int ignored(const fs::path &path) const {
        int ignored = 0;
        auto name = path.lexically_relative(git_repository_workdir(repo));
        return git_ignore_path_is_ignored(&ignored, repo, name.c_str()) ? -1 : ignored;
    }
};

// One pattern, never a shell expression. Match '*' within a component and
// '**' across zero or more directories, without recursive backtracking.
struct Glob {
    bool exclude = false, basename = false;
    vector<string> parts;
    bool parse(string pattern) {
        if (pattern.empty())
            return true;
        exclude = pattern.starts_with('!');
        if (exclude)
            pattern.erase(0, 1);
        basename = pattern.find('/') == string::npos;
        if (pattern.starts_with('/'))
            pattern.erase(0, 1);
        if (pattern.empty() || pattern.ends_with('/') || pattern.size() > 1024 ||
            !local::valid_path("/" + pattern))
            return false;
        for (const auto &part : fs::path(pattern)) {
            auto s = part.string();
            for (size_t i = 0; i < s.size(); ++i) {
                if (s[i] == '\\') {
                    if (++i >= s.size())
                        return false;
                    continue;
                }
                if (s[i] == '[' && (i = s.find(']', i + 1)) == string::npos)
                    return false;
            }
            parts.push_back(std::move(s));
        }
        return true;
    }
    bool matches(const fs::path &path) const {
        if (parts.empty())
            return true;
        if (basename)
            return !fnmatch(parts.front().c_str(), path.filename().c_str(), 0);
        vector<string> names;
        for (const auto &part : path)
            names.push_back(part.string());
        vector<char> ok(names.size() + 1);
        ok[0] = true;
        for (const auto &part : parts) {
            if (part == "**") {
                for (size_t i = 1; i < ok.size(); ++i)
                    ok[i] |= ok[i - 1];
            } else {
                for (size_t i = names.size(); i; --i)
                    ok[i] = ok[i - 1] && !fnmatch(part.c_str(), names[i - 1].c_str(), 0);
                ok[0] = false;
            }
        }
        return ok.back();
    }
};

GRegex *expression(const Options &options) {
    bool exact = options.mode == Case::Match;
    if (options.mode == Case::Smart)
        for (auto p = options.query.c_str(); *p; p = g_utf8_next_char(p))
            if (g_unichar_isupper(g_utf8_get_char(p)) || g_unichar_istitle(g_utf8_get_char(p)))
                exact = true;
    auto text = options.regex ? options.query : ui::take(g_regex_escape_string(options.query.c_str(), -1));
    if (options.whole)
        text = "(?<!\\w)(?:" + text + ")(?!\\w)";
    auto bounded = "(*LIMIT_MATCH=50000)(*LIMIT_DEPTH=256)(*LIMIT_HEAP=2048)" + text;
    return g_regex_new(bounded.c_str(), GRegexCompileFlags(exact ? 0 : G_REGEX_CASELESS),
                       G_REGEX_MATCH_DEFAULT, nullptr);
}

string snippet(string_view line, int hit) {
    size_t start = hit > 60 ? hit - 60 : 0;
    while (start && start < line.size() && (line[start] & 0xc0) == 0x80)
        --start;
    string result = start ? "…" : "";
    for (auto *p = line.data() + start; p < line.data() + line.size(); p = g_utf8_next_char(p)) {
        if (result.size() >= 160)
            return result + "…";
        if (local::unsafe(g_utf8_get_char(p)))
            result.push_back(' ');
        else
            result.append(p, g_utf8_next_char(p) - p);
    }
    return result;
}

bool valid_relative(const string &name) {
    if (name.empty() || name.size() > 900 || name.starts_with('/') || name.ends_with('/') ||
        name.find("//") != string::npos || ranges::count(name, '/') > 20)
        return false;
    for (const auto &part : fs::path(name))
        if (part == "." || part == ".." || part == ".git")
            return false;
    return true;
}

Results scan_impl(const string &root, const Options *search, const vector<string> *paths,
                  GCancellable *cancel, gint64 timeout_us) {
    auto started = g_get_monotonic_time();
    auto fail = [](const char *reason) { return Results{{}, reason}; };
    auto stopped = [&]() -> const char * {
        if (g_cancellable_is_cancelled(cancel))
            return "Cancelled";
        return g_get_monotonic_time() - started >= timeout_us ? "Time limit reached" : nullptr;
    };
    if (auto *message = stopped())
        return fail(message);
    if (!local::valid_path(root))
        return fail("Invalid project folder");
    error_code ec;
    fs::recursive_directory_iterator it;
    if (paths) {
        local::Fd dir{local::lookup((fs::path(root) / ".").string())};
        if (dir.fd < 0)
            return fail("Cannot read the project folder");
    } else {
        it = fs::recursive_directory_iterator(root, ec);
        if (ec)
            return fail("Cannot read the project folder");
    }
    Glob files;
    Ignore ignore;
    g_autoptr(GRegex) regex = nullptr;
    if (search) {
        if (search->query.empty() || search->query.size() > 1024 ||
            !g_utf8_validate(search->query.data(), search->query.size(), nullptr))
            return fail("Enter a valid search query");
        if (!files.parse(search->glob))
            return fail("Invalid file pattern");
        regex = expression(*search);
        if (!regex)
            return fail("Invalid regular expression");
    }
    if (!paths && !ignore.load(root))
        return fail("Cannot read Git ignore rules");
    Results result;
    size_t visited = 0, bytes = 0;
    constexpr size_t budget = 64 * 1024 * 1024;
    auto full = [&] {
        if (++visited > (search ? 12000u : 40000u) || bytes >= budget || result.items.size() >= 20000)
            result.capped = true;
        return result.capped;
    };
    auto scan_file = [&](const fs::path &path) -> const char * {
        if (!search) {
            result.items.push_back({path.string(), 0, {}});
            return nullptr;
        }
        auto relative = path.lexically_relative(root);
        if (files.matches(relative) == files.exclude)
            return nullptr;
        // A list does not traverse directories. Honor the same exclusion
        // that would have pruned a parent during a project walk.
        if (paths && files.exclude)
            for (auto dir = relative.parent_path(); !dir.empty(); dir = dir.parent_path())
                if (files.matches(dir))
                    return nullptr;

        // Pin the regular file before reading, including all parent checks.
        local::Fd pinned{local::lookup(path.string())};
        struct stat st{};
        if (!regular(pinned, st) || st.st_size < 0 || st.st_size > 256 * 1024) {
            ++result.skipped;
            return nullptr;
        }
        if (size_t(st.st_size) > budget - bytes) {
            result.capped = true;
            return nullptr;
        }
        local::Fd fd{
            open(("/proc/self/fd/" + to_string(pinned.fd)).c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK)};
        string data(st.st_size, 0);
        bytes += data.size();
        if (fd.fd < 0 || read(fd.fd, data.data(), data.size()) != st.st_size ||
            !g_utf8_validate(data.data(), data.size(), nullptr)) {
            ++result.skipped;
            return nullptr;
        }
        size_t pos = 0;
        int line = 1;
        while (pos < data.size()) {
            if (auto *message = stopped())
                return message;
            auto next = data.find('\n', pos);
            auto row = string_view(data).substr(pos, next - pos);
            if (row.ends_with('\r'))
                row.remove_suffix(1);
            g_autoptr(GMatchInfo) match = nullptr;
            g_autoptr(GError) issue = nullptr;
            if (search->regex && row.size() > 32768) {
                ++result.skipped;
            } else if (g_regex_match_full(regex, row.data(), row.size(), 0, G_REGEX_MATCH_DEFAULT, &match,
                                          &issue)) {
                int hit = 0;
                g_match_info_fetch_pos(match, 0, &hit, nullptr);
                result.items.push_back({path.string(), line, snippet(row, hit), hit + 1});
                if (result.items.size() >= 500) {
                    result.capped = true;
                    break;
                }
            }
            if (issue)
                return "Regular expression exceeded match limits";
            if (next == string::npos)
                break;
            pos = next + 1;
            ++line;
        }
        return nullptr;
    };

    if (paths) {
        set<string_view> seen;
        for (const auto &name : *paths) {
            if (auto *message = stopped())
                return fail(message);
            if (full())
                break;
            if (!valid_relative(name)) {
                ++result.skipped;
                continue;
            }
            auto path = fs::path(root) / name;
            if (path.native().size() > 900 || !local::valid_path(path.native())) {
                ++result.skipped;
                continue;
            }
            if (!seen.insert(name).second)
                continue;
            if (auto *message = scan_file(path))
                return fail(message);
        }
    } else {
        for (; !ec && it != fs::recursive_directory_iterator{}; it.increment(ec)) {
            if (auto *message = stopped())
                return fail(message);
            if (full())
                break;
            auto path = it->path();
            auto name = path.filename().string();
            if ((search && name.starts_with('.')) || name == ".git" || name == "node_modules" ||
                name == "target" || name == "build" || it.depth() > 20 || path.native().size() > 900 ||
                !local::valid_path(path.native())) {
                it.disable_recursion_pending();
                continue;
            }
            error_code error;
            auto status = it->symlink_status(error);
            if (!fs::is_directory(status) && !fs::is_regular_file(status))
                continue;
            if (ignore.repo) {
                if (fs::is_directory(status) && !safe_rules(path / ".gitignore")) {
                    ++result.skipped;
                    it.disable_recursion_pending();
                    continue;
                }
                auto ignored = ignore.ignored(path);
                if (ignored < 0)
                    return fail("Cannot read Git ignore rules");
                if (ignored) {
                    it.disable_recursion_pending();
                    continue;
                }
            }
            if (fs::is_directory(status)) {
                if ((files.exclude && files.matches(path.lexically_relative(root))) ||
                    access(path.c_str(), R_OK | X_OK)) {
                    it.disable_recursion_pending();
                }
                continue;
            }
            if (auto *message = scan_file(path))
                return fail(message);
            if (result.capped)
                break;
        }
    }
    if (ec)
        return fail("Could not finish reading the project");
    sort(result.items.begin(), result.items.end(),
         [](const Match &a, const Match &b) { return tie(a.path, a.line) < tie(b.path, b.line); });
    return result;
}

} // namespace

Results scan(const string &root, const optional<Options> &search, GCancellable *cancel, gint64 timeout_us) {
    if (!search || !search->changes_only)
        return scan_impl(root, search ? &*search : nullptr, nullptr, cancel, timeout_us);
    if (timeout_us <= 0)
        return {{}, "Time limit reached"};
    auto started = g_get_monotonic_time();
    auto changes = vim_git::changes(root, "HEAD", cancel);
    if (changes.root.empty() || (!changes.notice.empty() && changes.files.empty()))
        return {{}, changes.notice, changes.capped};
    vector<string> names;
    for (auto &file : changes.files) {
        if (file.change == '!')
            ++changes.skipped;
        else if (file.change != 'D')
            names.push_back(std::move(file.path));
    }
    auto result =
        scan_files(changes.root, names, *search, cancel, timeout_us - (g_get_monotonic_time() - started));
    result.capped |= changes.capped;
    result.skipped += changes.skipped;
    return result;
}

Results scan_files(const string &root, const vector<string> &relative_paths, const Options &search,
                   GCancellable *cancel, gint64 timeout_us) {
    return scan_impl(root, &search, &relative_paths, cancel, timeout_us);
}

optional<QuickQuery> quick_query(const string &root, const Results &index, string text) {
    // A leading colon never waits for the index. "./:12" can still name a file.
    if (text.starts_with(':')) {
        auto pos = vim::parse_position(string_view(text).substr(1));
        if (!pos)
            return nullopt;
        return QuickQuery{"", pos->line, pos->column};
    }
    if (text.starts_with("./"))
        text.erase(0, 2);
    auto indexed = [&](const string &name) {
        auto path = (fs::path(root) / name).string();
        auto it = lower_bound(index.items.begin(), index.items.end(), path,
                              [](const Match &m, const string &p) { return m.path < p; });
        return it != index.items.end() && it->path == path && !name.starts_with('/');
    };
    // The most specific indexed name wins, including a literal "notes:12"
    // or a position appended to a filename that already contains a colon.
    if (indexed(text))
        return QuickQuery{text, 0, 0, true};
    auto first = text.find(':');
    if (first == string::npos)
        return QuickQuery{text};
    auto colon = text.rfind(':');
    if (colon > first && !indexed(text.substr(0, colon)))
        colon = text.rfind(':', colon - 1);
    auto name = text.substr(0, colon);
    auto pos = vim::parse_position(string_view(text).substr(colon + 1));
    bool exact = indexed(name);
    if (!pos || name.empty() || (!exact && colon != first))
        return nullopt;
    return QuickQuery{name, pos->line, pos->column, exact};
}

Command history_command(function<bool()> available, function<void(const string &)> open) {
    return {"Git history", "simplegit log blame commits", std::move(available), std::move(open), '$'};
}

namespace {
using namespace ui;

int rank_path(string_view relative, const string &query) {
    auto path = local::fold(string(relative));
    string_view base = string_view(path).substr(path.find_last_of('/') + 1);
    if (base == query)
        return 0;
    if (base.starts_with(query))
        return 1;
    if (base.find(query) != string::npos)
        return 2;
    auto matches = [&](const char *p) {
        for (auto *q = query.c_str(); *q; q = g_utf8_next_char(q)) {
            auto c = g_utf8_get_char(q);
            while (*p && g_utf8_get_char(p) != c)
                p = g_utf8_next_char(p);
            if (!*p)
                return false;
            p = g_utf8_next_char(p);
        }
        return true;
    };
    if (matches(base.data()))
        return 3;
    if (path.find(query) != string::npos)
        return 4;
    return matches(path.c_str()) ? 5 : -1;
}

constexpr const char *modes[] = {"Smart case", "Match case", "Ignore case", nullptr};

string describe(const Options &o) {
    string s =
        "“" + o.query + "” · " + modes[static_cast<unsigned>(o.mode)] + (o.regex ? " · Regex" : " · Literal");
    if (o.whole)
        s += " · Whole words";
    if (!o.glob.empty())
        s += " · Files: " + o.glob;
    return s;
}

void message(GtkWidget *label, const string &text) {
    gtk_label_set_text(GTK_LABEL(label), text.c_str());
    gtk_widget_set_tooltip_text(label, text.empty() ? nullptr : text.c_str());
    visible(label, !text.empty());
}

struct Picker : enable_shared_from_this<Picker> {
    string root, pending, displayed;
    function<bool(const Match &)> jump;
    GtkWindow *dialog{};
    GtkWidget *list{}, *filter{}, *note{}, *summary{}, *stop{};
    GtkWidget *mode{}, *regex{}, *whole{}, *glob{};
    Results files;
    shared_ptr<FileIndex> cache;
    bool changes_only = false;
    function<void(const vector<Match> &)> publish;
    vector<Command> commands;
    vim::Picker editor;
    vim::Source source = vim::Source::None;
    vim::Choices choices;
    vim_git::Preview patch;
    vector<size_t> visible_rows;
    vim::Target document;
    shared_ptr<GCancellable> loading;
    bool waiting_for_vim = false;
    bool showing_commands = false;
    size_t generation = 0;
    shared_ptr<GCancellable> cancel;
    ~Picker() {
        if (loading)
            g_cancellable_cancel(loading.get());
        if (cancel)
            g_cancellable_cancel(cancel.get());
    }

    GtkWidget *options() {
        auto *menu = gtk_menu_button_new();
        gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(menu), "preferences-other-symbolic");
        gtk_widget_set_tooltip_text(menu, "Project search options");
        auto *popup = GTK_POPOVER(gtk_popover_new());
        auto *box = pad(column(8), 12);
        add(box, label("Project search", "heading"));
        mode = add(box, gtk_drop_down_new_from_strings(modes));
        gtk_widget_set_tooltip_text(mode,
                                    "Smart case ignores case unless the query contains uppercase letters.");
        regex = add(box, gtk_check_button_new_with_label("Regular expression"));
        whole = add(box, gtk_check_button_new_with_label("Match whole words"));
        add(box, label("Files to include or exclude"));
        glob = add(box, gtk_entry_new());
        gtk_entry_set_max_length(GTK_ENTRY(glob), 256);
        gtk_entry_set_placeholder_text(GTK_ENTRY(glob), "e.g. *.rs or !*.lock");
        gtk_widget_set_tooltip_text(
            glob, "One file pattern. Spaces and commas are literal. Leave empty for all searchable files.");
        auto *hint = add(box, label("Options apply to the next search.", "dim-label"));
        gtk_label_set_ellipsize(GTK_LABEL(hint), PANGO_ELLIPSIZE_NONE);
        gtk_popover_set_child(popup, box);
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(menu), GTK_WIDGET(popup));
        return menu;
    }

    void open(const Match &file) {
        if (!file.path.empty()) {
            local::Fd pinned{local::lookup(file.path)};
            struct stat st{};
            if (!regular(pinned, st)) {
                message(note, "File unavailable. Refresh and try again.");
                return;
            }
        }
        if (!jump(file)) {
            message(note, "Return to Vim before opening a file.");
            return;
        }
        gtk_window_destroy(dialog);
    }

    void execute(size_t index, const string &argument) {
        const auto &cmd = commands.at(index);
        if (!cmd.available()) {
            message(summary, "Return to Vim Normal mode and reopen Quick open.");
            return;
        }
        auto run = cmd.run;
        gtk_window_destroy(dialog);
        run(argument);
    }

    void command(size_t index, const string &argument = {}) {
        const auto &cmd = commands[index];
        auto title = cmd.title;
        if (!argument.empty())
            title += " · “" + argument + "”";
        auto *entry = option(title, [weak = weak_from_this(), index, argument, stamp = generation] {
            if (auto self = weak.lock(); self && self->generation == stamp)
                self->execute(index, argument);
        });
        gtk_widget_set_sensitive(entry, cmd.available());
    }

    void reset_choices(vim::Source next = vim::Source::None) {
        if (loading)
            g_cancellable_cancel(loading.get());
        loading.reset();
        choices = {};
        patch = {};
        document = {};
        visible_rows.clear();
        source = next;
        gtk_widget_set_sensitive(stop, bool(cancel));
    }

    void collect() {
        if (!loading || waiting_for_vim || (source == vim::Source::Related && cancel))
            return;
        if (source == vim::Source::Workspace) {
            check_paths({});
            return;
        }
        waiting_for_vim = true;
        editor.load(source, [weak = weak_from_this(), token = loading](vim::Choices result) {
            auto self = weak.lock();
            if (!self)
                return;
            self->waiting_for_vim = false;
            if (self->loading != token) {
                // The Vim bridge accepts one request at a time. Send only the
                // most recent prefix when the previous reply finally arrives.
                self->collect();
                return;
            }
            self->check_paths(std::move(result));
        });
    }

    void check_jump(const vim::Target &target) {
        if (loading)
            return;
        loading = shared_ptr<GCancellable>(g_cancellable_new(), g_object_unref);
        gtk_widget_set_sensitive(stop, true);
        message(summary, "Checking the selected change…");
        local::background<vim_git::Preview>(
            GTK_WIDGET(dialog),
            [root = root, path = target.path, token = loading] {
                return vim_git::preview(root, "HEAD", fs::path(path).lexically_relative(root), token.get());
            },
            [weak = weak_from_this(), token = loading, target, stamp = generation](vim_git::Preview current) {
                auto self = weak.lock();
                if (!self || self->loading != token)
                    return;
                self->loading.reset();
                gtk_widget_set_sensitive(self->stop, bool(self->cancel));
                if (self->patch.oid != current.oid || self->patch.text != current.text ||
                    self->patch.work_hash != current.work_hash) {
                    self->choices = {{}, "The file or HEAD changed. Refresh before jumping."};
                    self->patch = {};
                    self->render();
                } else if (self->generation != stamp)
                    self->render();
                else
                    self->open({target.path, target.line, {}, target.column});
            });
    }

    optional<size_t> selected_index() const {
        auto *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(list));
        if (!row || loading)
            return nullopt;
        size_t i = gtk_list_box_row_get_index(row);
        if (i >= visible_rows.size() || visible_rows[i] >= choices.items.size())
            return nullopt;
        return visible_rows[i];
    }

    bool preview_source() {
        if (source != vim::Source::FileIssues && source != vim::Source::Document &&
            source != vim::Source::GitHunks)
            return false;
        auto index = selected_index();
        if (!index || waiting_for_vim || !editor.peek)
            return true;
        auto item = choices.items[*index];
        if (!item.snapshot && item.path == document.path) {
            item.snapshot = document.snapshot;
            item.slot = document.slot;
        }
        if (!item.snapshot || !item.slot)
            return true;
        auto stamp = generation;
        auto weak = weak_from_this();
        waiting_for_vim = true;
        editor.peek(item, [weak, stamp, item, index](vim::Peek result) {
            auto self = weak.lock();
            if (!self)
                return;
            self->waiting_for_vim = false;
            if (self->generation != stamp || self->selected_index() != index) {
                self->collect();
                return;
            }
            if (!result.error.empty()) {
                message(self->summary, result.error);
                return;
            }
            auto jump = [weak, stamp, index] {
                if (auto self = weak.lock();
                    self && self->generation == stamp && self->selected_index() == index)
                    self->activate(self->choices.items[*index]);
            };
            Action diff;
            if (self->source == vim::Source::GitHunks)
                diff = [weak, stamp, index] {
                    if (auto self = weak.lock();
                        self && self->generation == stamp && self->selected_index() == index)
                        self->show_diff();
                };
            vim::show_peek(self->dialog, item, result, std::move(jump), std::move(diff));
        });
        return true;
    }

    bool show_diff() {
        if (source != vim::Source::GitHunks)
            return false;
        auto index = selected_index();
        if (!waiting_for_vim && index && *index < patch.hunks.size())
            vim_git::show_hunk(dialog, choices.items[*index].path, patch.oid, patch.hunks[*index]);
        return true;
    }

    void check_paths(vim::Choices rows) {
        // A separate patch travels with this one request. A late Vim reply
        // can never assign its hunks to a newer query.
        auto diff = make_shared<vim_git::Preview>();
        if ((source == vim::Source::Document || source == vim::Source::GitHunks) && rows.items.size() == 1)
            document = rows.items[0];
        auto index = source == vim::Source::Related ? make_shared<Results>(files) : nullptr;
        local::background<vim::Choices>(
            GTK_WIDGET(dialog),
            [root = root, source = source, rows = std::move(rows), token = loading, diff, index]() mutable {
                if (source != vim::Source::Workspace)
                    vim::project_only(root, rows);
                if (source == vim::Source::GitHunks && rows.error.empty()) {
                    if (rows.items.size() != 1)
                        return vim::Choices{{}, "Open a saved file in this project to inspect changes."};
                    const auto &path = rows.items[0].path;
                    *diff =
                        vim_git::preview(root, "HEAD", fs::path(path).lexically_relative(root), token.get());
                    if (!diff->hunks.empty() &&
                        (diff->work_hash.empty() || diff->work_hash != rows.items[0].text))
                        return vim::Choices{
                            {},
                            "Vim and disk differ or use an unsupported encoding. Check and reload the file."};
                    vim::Choices out;
                    out.error = diff->notice;
                    for (const auto &h : diff->hunks)
                        out.items.push_back({path, h.summary, h.line, 1});
                    return out;
                }
                if (!rows.error.empty() ||
                    (!index && source != vim::Source::Workspace && source != vim::Source::Document))
                    return std::move(rows);
                if (source != vim::Source::Workspace && rows.items.size() != 1)
                    return vim::Choices{{}, "Open a saved file in this project."};
                auto result = index
                                  ? related_files(root, rows.items[0].path, *index)
                                  : symbols(root, rows.items.empty() ? "" : rows.items[0].path, token.get());
                vim::Choices out{{}, std::move(result.error), result.capped, result.skipped};
                for (auto &m : result.items)
                    out.items.push_back({std::move(m.path), std::move(m.snippet), m.line, m.column});
                return out;
            },
            [weak = weak_from_this(), token = loading, diff](vim::Choices result) {
                if (auto self = weak.lock(); self && self->loading == token) {
                    self->patch = std::move(*diff);
                    self->loading.reset();
                    gtk_widget_set_sensitive(self->stop, bool(self->cancel));
                    self->choices = std::move(result);
                    self->render();
                }
            });
    }

    void activate(vim::Target target) {
        if (waiting_for_vim)
            return;
        if (source == vim::Source::GitHunks)
            check_jump(target);
        else if (!target.snapshot)
            open({target.path, target.line, {}, target.column});
        else if (editor.select && editor.select(target))
            gtk_window_destroy(dialog);
        else
            message(summary, "Vim changed. Reopen Quick open.");
    }

    bool show_choices(const string &text) {
        auto next = editor.load && !text.empty() ? vim::source(text.front()) : vim::Source::None;
        auto inspection = vim::inspect_query(text);
        bool inspecting = next == vim::Source::FileIssues;
        if (inspecting)
            next = inspection.source;
        if (next != source) {
            reset_choices(next);
            if (source != vim::Source::None) {
                loading = shared_ptr<GCancellable>(g_cancellable_new(), g_object_unref);
                gtk_widget_set_sensitive(stop, true);
                collect();
            }
        }
        if (source == vim::Source::None)
            return false;
        string name = inspecting ? inspection.name : vim::source_name(source);
        if (loading || !choices.error.empty()) {
            message(summary, loading ? "Reading " + name + "…" : choices.error);
            return true;
        }
        bool hunks = source == vim::Source::GitHunks;
        auto matches = inspecting ? vim::inspect_matches(choices, root, inspection)
                                  : vim::filter_choices(choices, root, text.substr(1));
        if (source == vim::Source::Related) {
            auto type = local::fold(text.substr(1));
            if (type == "test" || type == "header" || type == "source" || type == "documentation")
                erase_if(matches, [&](size_t i) { return local::fold(choices.items[i].text) != type; });
        }
        size_t count = hunks ? matches.size() : min<size_t>(8, matches.size());
        visible_rows.assign(matches.begin(), matches.begin() + count);
        for (size_t i = 0; i < count; ++i) {
            auto &target = choices.items[matches[i]];
            auto path = fs::path(target.path).lexically_relative(root).string();
            if (source != vim::Source::Windows && source != vim::Source::Buffers &&
                source != vim::Source::Recent && source != vim::Source::Related)
                path += ":" + to_string(target.line) + ":" + to_string(target.column);
            auto title = path;
            if (!target.text.empty())
                title = !target.snapshot || source == vim::Source::Windows ? target.text + "    " + path
                                                                           : path + "    " + target.text;
            auto *button = option(title, [weak = weak_from_this(), target, stamp = generation] {
                auto self = weak.lock();
                if (!self || self->generation != stamp)
                    return;
                self->activate(target);
            });
            gtk_widget_set_tooltip_text(button, title.c_str());
        }
        string msg =
            name + " · " + (count ? to_string(count) + " of " + to_string(matches.size()) : "No matches");
        if (choices.capped)
            msg += " · Limit reached";
        if (choices.skipped)
            msg += " · " + to_string(choices.skipped) + " skipped";
        if (count)
            msg += " · ↑ ↓ select · Enter to open";
        if (count && hunks)
            msg += " · Ctrl+D diff";
        if (count && editor.peek && (inspecting || source == vim::Source::Document))
            msg += " · Ctrl+Enter preview";
        message(summary, msg);
        return true;
    }

    bool catalog(const string &text) {
        if (show_choices(text))
            return true;
        if (text.empty())
            return false;
        // This is a reference, not a command list. Enter shows the config
        // key and never runs an action such as Save or Close.
        if (text.front() == '?' && !editor.shortcuts.empty()) {
            auto query = local::fold(text.substr(1));
            for (const auto &key : editor.shortcuts) {
                auto title = key.title;
                if (!key.chord.empty())
                    title += "    " + key.chord;
                if (!key.status.empty())
                    title += "  ·  " + key.status;
                if (local::fold(title + " " + key.id).find(query) == string::npos)
                    continue;
                auto *row = option(title, [weak = weak_from_this(), stamp = generation, key] {
                    if (auto self = weak.lock(); self && self->generation == stamp)
                        message(self->summary, "[keybindings]  " + key.id);
                });
                gtk_widget_set_tooltip_text(row, key.id.c_str());
            }
            message(summary, gtk_widget_get_first_child(list)
                                 ? "Vim shortcuts · Enter to show the configuration key"
                                 : "No matching shortcuts");
            return true;
        }
        if (text.front() != '>') {
            for (size_t i = 0; i < commands.size(); ++i)
                if (text.front() == commands[i].prefix) {
                    command(i, text.substr(1));
                    message(summary, "Enter to open · Use ./ for a literal filename");
                    return true;
                }
            return false;
        }
        auto query = local::fold(text.substr(1));
        auto start = query.find_first_not_of(' ');
        query = start == string::npos ? "" : query.substr(start);
        for (size_t i = 0; i < commands.size(); ++i) {
            const auto &cmd = commands[i];
            if (local::fold(cmd.title + " " + cmd.aliases).find(query) != string::npos)
                command(i);
        }
        message(summary, gtk_widget_get_first_child(list) ? "Vim commands · ↑ ↓ select · Enter to run"
                                                          : "No matching commands");
        return true;
    }

    GtkWidget *option(const string &title, Action activate) {
        auto *entry = styled(button(title, std::move(activate)), "flat");
        auto *label = GTK_LABEL(gtk_button_get_child(GTK_BUTTON(entry)));
        gtk_label_set_xalign(label, 0);
        gtk_label_set_ellipsize(label, PANGO_ELLIPSIZE_END);
        if (mode)
            return add(list, entry);
        auto *box = GTK_LIST_BOX(list);
        gtk_list_box_append(box, entry);
        if (!gtk_list_box_get_selected_row(box))
            gtk_list_box_select_row(box, gtk_list_box_get_row_at_index(box, 0));
        return entry;
    }

    void render(size_t limit = 100) {
        ++generation;
        if (mode)
            clear(list);
        else {
            while (auto *row = gtk_widget_get_first_child(list))
                gtk_list_box_remove(GTK_LIST_BOX(list), row);
            auto *view = GTK_SCROLLED_WINDOW(gtk_widget_get_ancestor(list, GTK_TYPE_SCROLLED_WINDOW));
            gtk_adjustment_set_value(gtk_scrolled_window_get_vadjustment(view), 0);
            showing_commands = catalog(gtk_editable_get_text(GTK_EDITABLE(filter)));
            if (showing_commands)
                return;
        }
        auto item = [this](const string &title, const Match &file) {
            option(title, [weak = weak_from_this(), file, ticket = generation] {
                if (auto self = weak.lock(); self && self->generation == ticket)
                    self->open(file);
            });
        };
        QuickQuery quick;
        string location;
        if (!mode) {
            auto parsed = quick_query(root, files, gtk_editable_get_text(GTK_EDITABLE(filter)));
            if (!parsed) {
                message(summary,
                        "Invalid location. Use file:line[:column] or :line[:column] with positive numbers.");
                return;
            }
            quick = std::move(*parsed);
            if (quick.line)
                location = "line " + to_string(quick.line) + ", byte column " + to_string(quick.column);
            if (quick.current()) {
                item("Go to " + location + " · Current buffer", {"", quick.line, {}, quick.column});
                message(summary, "Press Enter to move within the current buffer.");
                return;
            }
        }
        auto query = local::fold(quick.filter);
        // The index is sorted by path. Keep this order for equal scores,
        // including empty queries and all project text results.
        vector<pair<int, size_t>> ranked;
        for (size_t i = 0; i < files.items.size(); ++i) {
            int score = 0;
            if (!query.empty()) {
                const auto &name = files.items[i].path;
                auto relative = string_view(name).substr(root.size());
                if (relative.starts_with('/'))
                    relative.remove_prefix(1);
                if (quick.exact) {
                    if (relative != quick.filter)
                        continue;
                } else {
                    score = rank_path(relative, query);
                    if (score < 0)
                        continue;
                }
            }
            ranked.emplace_back(score, i);
        }
        size_t count = ranked.size();
        if (!query.empty() && !quick.exact)
            partial_sort(ranked.begin(), ranked.begin() + min(count, limit), ranked.end());
        for (size_t i = 0; i < min(count, limit); ++i) {
            const auto &match = files.items[ranked[i].second];
            auto path = fs::path(match.path).lexically_relative(root).string();
            if (quick.line)
                item(path + " · " + location, {match.path, quick.line, {}, quick.column});
            else if (match.line)
                item(path + ":" + to_string(match.line) + "    " + match.snippet, match);
            else
                item(path, match);
        }
        string msg = count ? to_string(min(count, limit)) + " of " + to_string(count) +
                                 (mode ? " matching lines" : " files")
                           : (mode ? "No matches" : "No matching files");
        if (count > limit) {
            msg += " · " + to_string(count - limit) + " hidden";
            if (mode)
                add(list, button("Show all matching lines", [this] { render(500); }));
        }
        if (files.capped)
            msg += " · Limit reached";
        if (files.skipped)
            msg += " · " + to_string(files.skipped) + " skipped";
        if (!displayed.empty())
            msg += " · " + displayed;
        if (!location.empty())
            msg += " · " + location;
        if (!mode && count)
            msg += " · ↑ ↓ select · Enter to open";
        message(summary, msg);
    }

    void cancel_work() {
        if (loading) {
            reset_choices(source);
            choices.error = "Cancelled. Refresh to reload.";
            render();
        }
        if (!cancel)
            return;
        g_cancellable_cancel(cancel.get());
        cancel.reset();
        gtk_widget_set_sensitive(stop, false);
        message(note, mode ? "Search cancelled · " + pending : "Indexing cancelled");
    }

    void refresh() {
        bool related = source == vim::Source::Related;
        if (source != vim::Source::None) {
            reset_choices();
            if (!related) {
                render();
                return;
            }
        }
        cancel_work();
        optional<Options> search;
        if (mode) {
            string text = gtk_editable_get_text(GTK_EDITABLE(filter));
            if (text.empty()) {
                message(note, "Enter text, then press Enter or click Search.");
                return;
            }
            auto selected_mode = gtk_drop_down_get_selected(GTK_DROP_DOWN(mode));
            search = Options{text, selected_mode <= 2 ? Case(selected_mode) : Case::Smart,
                             bool(gtk_check_button_get_active(GTK_CHECK_BUTTON(regex))),
                             bool(gtk_check_button_get_active(GTK_CHECK_BUTTON(whole))),
                             gtk_editable_get_text(GTK_EDITABLE(glob))};
            search->changes_only = changes_only;
            pending = describe(*search);
        }
        size_t revision = 0;
        if (cache) {
            cache->root = root;
            cache->snapshot.reset();
            revision = ++cache->revision;
        }
        message(note, mode ? "Searching… · " + pending : "Reading project…");
        gtk_widget_set_sensitive(stop, true);
        cancel = shared_ptr<GCancellable>(g_cancellable_new(), g_object_unref);
        if (related)
            render();
        // Controls can change while a worker runs. Only the latest request
        // may replace the displayed list, and only on success.
        local::background<Results>(
            GTK_WIDGET(dialog),
            [root = root, search, token = cancel] { return scan(root, search, token.get()); },
            [weak = weak_from_this(), token = cancel, revision](Results result) {
                auto self = weak.lock();
                if (!self || self->cancel != token)
                    return;
                self->cancel.reset();
                gtk_widget_set_sensitive(self->stop, bool(self->loading));
                if (!result.error.empty()) {
                    message(self->note, result.error + (self->mode ? " · " + self->pending : ""));
                    if (self->source == vim::Source::Related) {
                        self->reset_choices(self->source);
                        self->choices.error = "Refresh to reload related files.";
                        self->render();
                    }
                    return;
                }
                self->files = std::move(result);
                if (self->cache && self->cache->revision == revision)
                    self->cache->snapshot = self->files;
                if (self->mode && self->publish && !self->files.items.empty())
                    self->publish(self->files.items);
                self->displayed = self->pending;
                message(self->note, "");
                // A completed filename scan must not reset the user's command selection.
                if (!self->showing_commands)
                    self->render();
                else if (self->source == vim::Source::Related)
                    self->collect();
            });
    }
};

// Move the highlight without moving keyboard focus out of the query entry.
gboolean navigate(GtkEventControllerKey *, guint key, guint, GdkModifierType mods, GtkWidget *list) {
    if ((mods & gtk_accelerator_get_default_mod_mask()) ||
        (key != GDK_KEY_Up && key != GDK_KEY_Down && key != GDK_KEY_Page_Up && key != GDK_KEY_Page_Down))
        return false;
    auto *current = GTK_WIDGET(gtk_list_box_get_selected_row(GTK_LIST_BOX(list)));
    if (!current)
        return true;
    auto *view = GTK_SCROLLED_WINDOW(gtk_widget_get_ancestor(list, GTK_TYPE_SCROLLED_WINDOW));
    auto *scroll = gtk_scrolled_window_get_vadjustment(view);
    int steps = 1;
    if (key == GDK_KEY_Page_Up || key == GDK_KEY_Page_Down)
        steps = max(1, int(gtk_adjustment_get_page_size(scroll)) / max(1, gtk_widget_get_height(current)));
    bool up = key == GDK_KEY_Up || key == GDK_KEY_Page_Up;
    while (steps-- > 0) {
        auto *next = up ? gtk_widget_get_prev_sibling(current) : gtk_widget_get_next_sibling(current);
        if (!next)
            break;
        current = next;
    }
    gtk_list_box_select_row(GTK_LIST_BOX(list), GTK_LIST_BOX_ROW(current));
    graphene_rect_t bounds;
    if (gtk_widget_compute_bounds(current, list, &bounds))
        gtk_adjustment_clamp_page(scroll, bounds.origin.y, bounds.origin.y + bounds.size.height);
    return true;
}
} // namespace

GtkWindow *picker(GtkWindow *parent, const string &root, bool search, function<bool(const Match &)> open,
                  vector<Command> commands, function<void(const vector<Match> &)> publish,
                  vim::Picker vim_picker, Options initial, shared_ptr<FileIndex> index) {
    auto state = make_shared<Picker>();
    if (!search)
        state->cache = std::move(index);
    state->editor = std::move(vim_picker);
    state->commands = std::move(commands);
    state->publish = std::move(publish);
    state->root = root;
    state->jump = std::move(open);
    auto *panel = pad(column(), 14);
    state->changes_only = search && initial.changes_only;
    auto *title = !search ? "Quick open" : state->changes_only ? "Search changed files" : "Search project";
    state->dialog = dialog(parent, title, 590, 550, panel);
    add(panel, label(root, "dim-label"));
    if (state->changes_only)
        add(panel, label("HEAD → working files   ·   Includes untracked files   ·   Searches whole files",
                         "caption"));
    auto *controls = add(panel, row());
    state->filter = add(controls, expand(gtk_entry_new()));
    gtk_entry_set_placeholder_text(GTK_ENTRY(state->filter), search
                                                                 ? "Search text, then Enter"
                                                                 : "Filter project files · :line · >command");
    if (!search && any_of(state->commands.begin(), state->commands.end(),
                          [](const Command &cmd) { return cmd.prefix == '$'; }))
        gtk_widget_set_tooltip_text(state->filter, "$ commits   ·   ] compare ref   ·   + search changes   · "
                                                   "  [git hunks   ·   ./ literal filename");
    gtk_entry_set_max_length(GTK_ENTRY(state->filter), search ? 1024 : 256);
    connect(state->filter, "activate", [state] {
        if (state->mode)
            state->refresh();
        else if (auto *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(state->list)))
            g_signal_emit_by_name(gtk_list_box_row_get_child(row), "clicked");
    });
    if (search) {
        add(controls, state->options());
        gtk_editable_set_text(GTK_EDITABLE(state->filter), initial.query.c_str());
        gtk_drop_down_set_selected(GTK_DROP_DOWN(state->mode), unsigned(initial.mode));
        gtk_check_button_set_active(GTK_CHECK_BUTTON(state->regex), initial.regex);
        gtk_check_button_set_active(GTK_CHECK_BUTTON(state->whole), initial.whole);
        gtk_editable_set_text(GTK_EDITABLE(state->glob), initial.glob.c_str());
    } else {
        connect(state->filter, "changed", [state] { state->render(); });
        if (state->editor.load) {
            gtk_entry_set_placeholder_text(GTK_ENTRY(state->filter),
                                           "Filter project files · :line · >command · &quickfix");
            auto *help = gtk_menu_button_new();
            gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(help), "help-about-symbolic");
            gtk_widget_set_tooltip_text(help, "Quick open shortcuts");
            auto *popup = GTK_POPOVER(gtk_popover_new());
            auto *guide = pad(column(6), 14);
            add(guide, label("Quick open", "heading"));
            for (const char *line :
                 {"file:line:column  ·  :line  ·  >command    ? Shortcuts",
                  "& Quickfix    [ This file    = Location list",
                  "% Buffers    ~ Windows    , Edits    ' Recent files",
                  "@ Document symbols    # Project symbols", "! Search text    ^ TODOs    $ Git history",
                  "] Compare ref    + Search changes    [git File hunks",
                  "[error    [warning    [symbol    [test    * Related files",
                  "Ctrl+Enter previews source in [ and @ results.", "Use ./ for a literal filename."})
                add(guide, label(line));
            gtk_popover_set_child(popup, guide);
            gtk_menu_button_set_popover(GTK_MENU_BUTTON(help), GTK_WIDGET(popup));
            add(controls, help);
        }
    }
    add(controls, button(search ? "Search" : "Refresh", [state] { state->refresh(); }));
    state->stop = add(controls, button("Stop", [state] { state->cancel_work(); }));
    gtk_widget_set_sensitive(state->stop, false);
    state->note = add(panel, label(""));
    state->summary = add(panel, label("", "dim-label"));
    visible(state->summary, false);
    state->list = search ? column(1) : gtk_list_box_new();
    add(panel, scroll(state->list));
    if (!search) {
        auto *keys = gtk_event_controller_key_new();
        gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
        g_signal_connect(keys, "key-pressed",
                         G_CALLBACK(+[](GtkEventControllerKey *, guint key, guint, GdkModifierType mods,
                                        gpointer data) -> gboolean {
                             if ((mods & gtk_accelerator_get_default_mod_mask()) != GDK_CONTROL_MASK)
                                 return false;
                             auto *self = static_cast<Picker *>(data);
                             if (key == GDK_KEY_Return || key == GDK_KEY_KP_Enter)
                                 return self->preview_source();
                             return gdk_keyval_to_lower(key) == GDK_KEY_d && self->show_diff();
                         }),
                         state.get());
        g_signal_connect_object(keys, "key-pressed", G_CALLBACK(navigate), state->list, G_CONNECT_DEFAULT);
        gtk_widget_add_controller(state->filter, keys);
    }
    connect(GTK_WIDGET(state->dialog), "unmap", [state] {
        ++state->generation;
        state->reset_choices();
        state->cancel_work();
    });
    if (state->cache && state->cache->root == root && state->cache->snapshot) {
        state->files = *state->cache->snapshot;
        state->render();
    } else
        state->refresh();
    gtk_window_present(state->dialog);
    gtk_widget_grab_focus(state->filter);
    return state->dialog;
}
} // namespace temper::project_search
