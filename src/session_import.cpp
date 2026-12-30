#include "session_import.hpp"
#include "ui.hpp"
#include <algorithm>
#include <charconv>
#include <fcntl.h>
#include <filesystem>
#include <json-glib/json-glib.h>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

namespace temper::session {
namespace {
using namespace std;
namespace fs = std::filesystem;
constexpr size_t anvil_bytes = 4 * 1024 * 1024, forge_bytes = 20 * 1024 * 1024 + 64 * 1024;
constexpr unsigned max_tabs = 32, max_per_tab = 16, max_panes = 64;

void check(bool ok, const char *message = "Invalid or unsupported saved layout.") {
    if (!ok)
        throw runtime_error(message);
}

bool plain(string_view s, size_t limit) {
    if (s.size() > limit || !g_utf8_validate(s.data(), s.size(), nullptr))
        return false;
    for (auto *p = s.data(); p < s.data() + s.size(); p = g_utf8_next_char(p)) {
        auto c = g_utf8_get_char(p);
        if (g_unichar_iscntrl(c) || g_unichar_type(c) == G_UNICODE_FORMAT || c == 0x2028 || c == 0x2029)
            return false;
    }
    return true;
}

string read_state(const string &path) {
    check(path.starts_with('/') && plain(path, 4096) && !path.ends_with(".active"),
          "Select an absolute path to a saved window, not a live .active file.");
    struct File {
        int fd;
        ~File() {
            if (fd >= 0)
                close(fd);
        }
    };
    // Inspect a fixed inode before opening it for reading. Never create or
    // modify an upstream lock, claim, permission, checkpoint or quarantine.
    File ref{open(path.c_str(), O_PATH | O_NOFOLLOW | O_CLOEXEC)};
    struct stat st{};
    check(ref.fd >= 0 && fstat(ref.fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_nlink == 1 &&
              st.st_uid == geteuid() && !(st.st_mode & 0022),
          "Choose a regular file you own, without links or shared write access.");
    check(st.st_size > 0 && st.st_size <= off_t(forge_bytes), "The snapshot is empty or too large.");
    File file{open(("/proc/self/fd/" + to_string(ref.fd)).c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC)};
    check(file.fd >= 0, "Cannot read this snapshot.");
    string data(st.st_size + 1, 0);
    size_t used = 0;
    while (used < data.size()) {
        auto n = read(file.fd, data.data() + used, data.size() - used);
        if (n < 0 && errno == EINTR)
            continue;
        check(n >= 0, "Cannot read this snapshot.");
        if (!n)
            break;
        used += n;
    }
    check(used == size_t(st.st_size) && g_utf8_validate(data.data(), used, nullptr),
          "The snapshot changed during reading or is not valid UTF-8.");
    data.resize(used);
    return data;
}

using Json = unique_ptr<JsonParser, decltype(&g_object_unref)>;
Json parse(string_view text) {
    // Bound nesting and nodes before constructing a DOM, including metadata
    // we intentionally ignore. Reject escaped NUL before GLib string conversion.
    int depth = 0;
    bool quoted = false;
    size_t tokens = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        char c = text[i];
        if (quoted && c == '\\') {
            check(text.substr(i, 6) != "\\u0000");
            ++i;
        } else if (c == '"')
            quoted = !quoted;
        else if (!quoted) {
            if (c == '[' || c == '{')
                check(++depth <= 28);
            if (c == ']' || c == '}')
                check(--depth >= 0);
            if (c == ',' || c == ':')
                check(++tokens <= 48000);
        }
    }
    check(!quoted && depth == 0);
    Json parser(json_parser_new(), g_object_unref);
#if JSON_CHECK_VERSION(1, 10, 0)
    json_parser_set_strict(parser.get(), true);
#endif
    struct Members {
        set<pair<JsonObject *, string>> seen;
        bool duplicate = false;
    } members;
    auto signal =
        g_signal_connect(parser.get(), "object-member",
                         G_CALLBACK(+[](JsonParser *, JsonObject *obj, const char *name, Members *m) {
                             if (!m->seen.emplace(obj, name).second)
                                 m->duplicate = true;
                         }),
                         &members);
    bool ok = json_parser_load_from_data(parser.get(), text.data(), text.size(), nullptr);
    g_signal_handler_disconnect(parser.get(), signal);
    check(ok && !members.duplicate);
    return parser;
}

JsonObject *object(JsonNode *node) {
    check(node && JSON_NODE_HOLDS_OBJECT(node));
    return json_node_get_object(node);
}
bool has(JsonObject *o, const char *key) {
    auto *n = json_object_get_member(o, key);
    return n && !JSON_NODE_HOLDS_NULL(n);
}
string text(JsonObject *o, const char *key) {
    auto *node = json_object_get_member(o, key);
    check(node && json_node_get_value_type(node) == G_TYPE_STRING);
    return json_node_get_string(node);
}
int integer(JsonObject *o, const char *key, int low = 0, int high = G_MAXINT) {
    auto *node = json_object_get_member(o, key);
    check(node && json_node_get_value_type(node) == G_TYPE_INT64);
    auto value = json_node_get_int(node);
    check(value >= low && value <= high);
    return int(value);
}
bool flag(JsonObject *o, const char *key, bool fallback = false) {
    if (!has(o, key))
        return fallback;
    auto *node = json_object_get_member(o, key);
    check(json_node_get_value_type(node) == G_TYPE_BOOLEAN);
    return json_node_get_boolean(node);
}

bool local_directory(const string &path) {
    if (!path.starts_with('/') || !plain(path, 4096))
        return false;
    fs::path dir(path);
    for (const auto &part : dir)
        if (part == "..")
            return false;
    error_code ec;
    auto resolved = fs::canonical(dir, ec);
    if (dir.has_relative_path() && dir.filename().empty())
        dir = dir.parent_path();
    return !ec && resolved == dir.lexically_normal() && fs::is_directory(resolved, ec) &&
           !access(path.c_str(), X_OK);
}

struct Layout {
    Preview preview;
    unsigned per_tab = 0;
    bool forge = false;
    bool named = false;

    void leaf(Page &page, string mode, string cwd, bool foreign) {
        check(++per_tab <= max_per_tab && ++preview.panes <= max_panes,
              "Limits are 16 panes per tab and 64 panes per window.");
        check(!forge || foreign || !cwd.empty(), "A Forge pane is missing its local directory.");
        if (mode == "vte")
            mode = "shell";
        check(mode == "shell" || mode == "chat" || mode == "block" || mode == "unified",
              "Unsupported terminal mode.");
        if (foreign || cwd.empty()) {
            ++preview.home_substitutions;
            cwd = g_get_home_dir();
        }
        check(local_directory(cwd),
              "A local directory is missing, inaccessible, or uses links or parent components.");
        page.nodes.push_back({mode, cwd});
    }

    void tree(Page &page, JsonObject *node, unsigned depth = 1) {
        check(depth <= max_per_tab, "The pane tree is too deep.");
        auto type = text(node, "type");
        if (type == "split") {
            auto axis = text(node, "orientation");
            check(axis == "h" || axis == "v");
            page.nodes.push_back({axis == "h" ? "columns" : "rows", {}, integer(node, "position", 0, 16384)});
            tree(page, object(json_object_get_member(node, "start")), depth + 1);
            tree(page, object(json_object_get_member(node, "end")), depth + 1);
            return;
        }
        check(type == "leaf" && !has(node, "start") && !has(node, "end"));
        if (forge) {
            check(has(node, "dir") && has(node, "sid"));
            if (per_tab == 0) {
                named = flag(node, "custom_title", true);
                page.pinned = flag(node, "pinned");
            }
            page.privacy |= flag(node, "private_title");
        }
        bool foreign = flag(node, "cwd_external") || has(node, "remote_name") || has(node, "cmds");
        string cwd;
        auto key = forge ? "dir" : "cwd";
        if (!foreign && has(node, key))
            cwd = text(node, key);
        auto mode =
            forge ? (has(node, "presentation") ? text(node, "presentation") : "unified") : text(node, "mode");
        leaf(page, mode, cwd, foreign);
    }
    Page &tab() {
        check(preview.pages.size() < max_tabs, "A window may contain at most 32 tabs.");
        per_tab = 0;
        named = false;
        return preview.pages.emplace_back();
    }
    void finish_tab(Page &page, const string &title, unsigned selected = 0) {
        if (named && !page.privacy && plain(title, 1024))
            page.name = title;
        check(selected < per_tab);
        unsigned i = 0;
        for (auto &node : page.nodes)
            if (!node.cwd.empty())
                node.active = i++ == selected;
    }
    Preview finish(unsigned index) {
        check(index < preview.pages.size(), "No matching active tab in the snapshot.");
        preview.pages[index].active = true;
        return std::move(preview);
    }
};

// anvil/src/session.rs: bare SavedSession and version 1 SessionEnvelope.
Preview anvil(string_view data) {
    check(data.size() <= anvil_bytes, "Anvil snapshots are limited to 4 MiB.");
    auto document = parse(data);
    auto *session = object(json_parser_get_root(document.get()));
    if (has(session, "format") || has(session, "payload") || has(session, "version")) {
        check(text(session, "format") == "anvil-session" && integer(session, "version") == 1);
        auto *body = object(json_object_get_member(session, "payload"));
        check(text(body, "kind") == "workspace", "The saved window is empty.");
        session = object(json_object_get_member(body, "session"));
    }
    auto *node = json_object_get_member(session, "tabs");
    check(node && JSON_NODE_HOLDS_ARRAY(node));
    auto *tabs = json_node_get_array(node);
    Layout layout;
    layout.preview.source = "Anvil";
    for (unsigned i = 0; i < json_array_get_length(tabs); ++i) {
        auto *item = object(json_array_get_element(tabs, i));
        auto &page = layout.tab();
        page.privacy = flag(item, "private_title");
        page.pinned = flag(item, "pinned");
        check(has(item, "custom_title"));
        layout.named = flag(item, "custom_title");
        layout.tree(page, object(json_object_get_member(item, "layout")));
        layout.finish_tab(page, text(item, "title"),
                          has(item, "focused_leaf") ? integer(item, "focused_leaf") : 0);
    }
    return layout.finish(integer(session, "active"));
}

string unescape(string_view field) {
    string result;
    for (size_t i = 0; i < field.size(); ++i) {
        if (field[i] == '\\' && i + 1 < field.size()) {
            char c = field[i + 1];
            if (c == 'n' || c == 't' || c == '\\') {
                result += (c == 'n' ? '\n' : c == 't' ? '\t' : '\\');
                ++i;
                continue;
            }
        }
        result += field[i];
    }
    return result;
}

// forge/src/state.rs: a line protocol with an extra escaping layer around
// the JSON pane tree. A saved legacy command string is never tokenized.
Preview forge(string_view data) {
    Layout layout;
    layout.preview.source = "Forge";
    layout.forge = true;
    unsigned selected = 0;
    bool seen_index = false;
    while (!data.empty()) {
        auto lf = data.find('\n');
        auto row = data.substr(0, lf);
        data.remove_prefix(lf == string_view::npos ? data.size() : lf + 1);
        if (row.ends_with('\r'))
            row.remove_suffix(1);
        if (row.empty() || row.starts_with("ai_conversation="))
            continue;
        if (row.starts_with("current_page=")) {
            check(!seen_index);
            seen_index = true;
            row.remove_prefix(13);
            auto [tail, ec] = from_chars(row.data(), row.data() + row.size(), selected);
            check(ec == errc{} && tail == row.data() + row.size());
            continue;
        }
        auto &page = layout.tab();
        string title;
        if (row.starts_with("tab=")) {
            row.remove_prefix(4);
            auto sep = row.find('\t');
            if (sep != string_view::npos) {
                title = unescape(row.substr(0, sep));
                row.remove_prefix(sep + 1);
                auto end = row.find('\t');
                auto value = unescape(row.substr(0, end));
                if (end == string_view::npos && value.starts_with('{')) {
                    auto doc = parse(value);
                    layout.tree(page, object(json_parser_get_root(doc.get())));
                } else {
                    layout.named = true;
                    auto sid = end == string_view::npos ? string_view{} : row.substr(end + 1);
                    auto third = sid.find('\t');
                    bool command = third != string_view::npos && third + 1 < sid.size();
                    layout.leaf(page, "unified", value, command);
                }
            } else
                layout.leaf(page, "unified", unescape(row), false);
        } else {
            check(row.starts_with('/'));
            layout.leaf(page, "unified", string(row), false);
        }
        layout.finish_tab(page, title);
    }
    return layout.finish(selected);
}
} // namespace

Preview read_layout(const string &path) {
    auto contents = read_state(path);
    auto pos = contents.find_first_not_of(" \t\r\n");
    check(pos != string::npos);
    if (contents[pos] == '{')
        return anvil(contents);
    return forge(contents);
}

namespace {
using namespace ui;
vector<string> sources() {
    fs::path root(g_get_user_config_dir());
    vector<string> result;
    for (auto folder : {root / "anvil", root / "forge", root / "forge" / "windows"}) {
        error_code ec;
        if (!fs::is_directory(fs::symlink_status(folder, ec)))
            continue;
        fs::directory_iterator it(folder, ec);
        int scanned = 0;
        for (; !ec && it != fs::directory_iterator{} && ++scanned <= 4096; it.increment(ec)) {
            auto path = it->path();
            auto name = path.filename().string();
            if (!name.ends_with(".state") || name.find(".claim.") != string::npos ||
                (!name.starts_with("tabs.") && !name.starts_with("window-")) || !plain(path.string(), 4096))
                continue;
            if (fs::is_regular_file(it->symlink_status(ec)))
                result.push_back(path.string());
            if (result.size() >= 96)
                return result;
        }
    }
    ranges::sort(result);
    return result;
}

string summary(const Preview &preview) {
    ostringstream s;
    s << preview.source << "   ·   " << preview.pages.size() << " tabs   ·   " << preview.panes
      << " new local shells\n";
    if (preview.home_substitutions)
        s << preview.home_substitutions
          << " panes use your home directory because the saved pane was remote, "
          << "had a startup command, or had no local directory.\n";
    unsigned index = 0;
    for (auto &page : preview.pages) {
        s << "\nTab " << ++index;
        if (page.privacy)
            s << "   ·   Private";
        else if (!page.name.empty())
            s << "   ·   " << page.name;
        if (page.pinned)
            s << "   ·   Pinned";
        if (page.active)
            s << "   ·   Selected";
        s << "\n";
        auto it = page.nodes.begin();
        auto render = [&](auto &&self, int depth) -> void {
            const auto &n = *it++;
            s << string(depth * 2, ' ');
            if (n.type == "columns" || n.type == "rows") {
                s << (n.type == "columns" ? "Left / right" : "Top / bottom") << "\n";
                self(self, depth + 1);
                self(self, depth + 1);
            } else {
                s << (n.active ? "› " : "  ") << n.type << "   " << n.cwd << "\n";
            }
        };
        render(render, 1);
    }
    return s.str();
}

struct Review : enable_shared_from_this<Review> {
    GtkWindow *window{};
    GtkWidget *path{}, *review{}, *open{}, *result{}, *choices{};
    function<void(Preview)> accept;
    vector<string> files;
    Preview snapshot;
    bool reading = false;

    void show(const string &message) {
        auto *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(result));
        gtk_text_buffer_set_text(buffer, message.c_str(), -1);
    }
    void invalidate() {
        snapshot = {};
        gtk_widget_set_sensitive(open, false);
        show("Choose a saved window or enter an absolute path. Preview checks the file without changing it.");
    }
    void preview() {
        if (reading)
            return;
        invalidate();
        show("Reading layout…");
        reading = true;
        gtk_widget_set_sensitive(review, false);
        struct Work {
            weak_ptr<Review> owner;
            string path, error;
            Preview result;
        };
        auto *task = g_task_new(
            nullptr, nullptr,
            [](GObject *, GAsyncResult *res, gpointer) {
                auto *work = static_cast<Work *>(g_task_get_task_data(G_TASK(res)));
                auto self = work->owner.lock();
                if (!self)
                    return;
                self->reading = false;
                gtk_widget_set_sensitive(self->review, true);
                if (work->path != gtk_editable_get_text(GTK_EDITABLE(self->path)))
                    return;
                if (!work->error.empty())
                    return self->show(work->error);
                self->snapshot = std::move(work->result);
                self->show(summary(self->snapshot));
                gtk_widget_set_sensitive(self->open, true);
            },
            nullptr);
        g_task_set_task_data(task,
                             new Work{weak_from_this(), gtk_editable_get_text(GTK_EDITABLE(path)), {}, {}},
                             [](gpointer p) { delete static_cast<Work *>(p); });
        g_task_run_in_thread(task, [](GTask *t, gpointer, gpointer p, GCancellable *) {
            auto *work = static_cast<Work *>(p);
            try {
                work->result = read_layout(work->path);
            } catch (const exception &e) {
                work->error = e.what();
            }
            g_task_return_boolean(t, true);
        });
        g_object_unref(task);
    }
    void confirm() {
        if (reading || snapshot.pages.empty())
            return;
        // Only apply the reviewed object. A replacement snapshot cannot add
        // new paths or splits between preview and confirmation.
        for (auto &page : snapshot.pages)
            for (auto &node : page.nodes)
                if (!node.cwd.empty() && !local_directory(node.cwd)) {
                    invalidate();
                    return show("A directory changed. Check the snapshot and preview again.");
                }
        gtk_window_destroy(window);
        accept(std::move(snapshot));
    }
};
} // namespace

void choose_layout(GtkWindow *parent, function<void(Preview)> accept) {
    auto self = make_shared<Review>();
    self->accept = std::move(accept);
    auto *panel = pad(column(10), 16);
    self->window = dialog(parent, "Import Anvil / Forge window", 720, 540, panel);
    auto *caption = add(
        panel, label("Open new tabs in this window. Only trust directories where you would start a shell. "
                     "Saved programs, remote connections, history and conversations are never imported."));
    gtk_label_set_ellipsize(GTK_LABEL(caption), PANGO_ELLIPSIZE_NONE);
    gtk_label_set_wrap(GTK_LABEL(caption), true);
    self->files = sources();
    if (!self->files.empty()) {
        auto *names = gtk_string_list_new(nullptr);
        gtk_string_list_append(names, "Select a saved window…");
        for (const auto &file : self->files) {
            auto relative = fs::path(file).lexically_relative(g_get_user_config_dir()).string();
            gtk_string_list_append(names, relative.c_str());
        }
        self->choices = add(panel, gtk_drop_down_new(G_LIST_MODEL(names), nullptr));
        g_signal_connect(self->choices, "notify::selected",
                         G_CALLBACK(+[](GtkDropDown *drop, GParamSpec *, Review *state) {
                             auto index = gtk_drop_down_get_selected(drop);
                             if (index > 0 && index <= state->files.size())
                                 gtk_editable_set_text(GTK_EDITABLE(state->path),
                                                       state->files[index - 1].c_str());
                         }),
                         self.get());
    }
    auto *inputs = add(panel, row());
    self->path = add(inputs, expand(gtk_entry_new()));
    gtk_entry_set_placeholder_text(GTK_ENTRY(self->path), "Absolute path to tabs.state or window-….state");
    self->review = add(inputs, button("Preview", [self] { self->preview(); }));
    self->result = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(self->result), false);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(self->result), true);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(self->result), GTK_WRAP_WORD_CHAR);
    add(panel, scroll(self->result));
    auto *buttons = add(panel, row());
    gtk_widget_set_halign(buttons, GTK_ALIGN_END);
    add(buttons, button("Cancel", [self] { gtk_window_destroy(self->window); }));
    self->open = add(buttons, button("Open local tabs", [self] { self->confirm(); }));
    connect(self->path, "changed", [self] { self->invalidate(); });
    connect(self->path, "activate", [self] { self->preview(); });
    self->invalidate();
    gtk_window_present(self->window);
}
} // namespace temper::session
