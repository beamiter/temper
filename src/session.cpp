#include "saved_windows.hpp"
#include "session_import.hpp"
#include "window.hpp"

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace temper {
namespace {
using namespace std;
constexpr int max_slots = 64, max_panes = 64, max_depth = 20;
constexpr size_t max_bytes = 512 * 1024;
constexpr auto slot_key = "temper-session-slot";

// Lock a separate inode, since every snapshot write replaces the file atomically.
// GTK releases the lease when the corresponding window is finalized.
struct Slot {
    string path;
    int fd = -1;
    ~Slot() {
        if (fd >= 0)
            close(fd);
    }
};

bool private_file(int fd) {
    struct stat st{};
    return fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == getuid() &&
           !(st.st_mode & 0077) && st.st_nlink == 1;
}

unique_ptr<Slot> claim(const string &path) {
    auto s = make_unique<Slot>();
    s->path = path;
    s->fd = open((path + ".lock").c_str(), O_CLOEXEC | O_NOFOLLOW | O_RDWR | O_CREAT | O_NONBLOCK, 0600);
    if (!private_file(s->fd) || flock(s->fd, LOCK_EX | LOCK_NB))
        return {};
    return s;
}

Slot *attach(GtkWindow *win, unique_ptr<Slot> s) {
    auto *slot = s.release();
    g_object_set_data_full(G_OBJECT(win), slot_key, slot, [](gpointer p) { delete static_cast<Slot *>(p); });
    return slot;
}

string directory(bool create = true) {
    auto dir = state_dir() + "/windows";
    struct stat st{};
    if ((create && g_mkdir_with_parents(dir.c_str(), 0700)) || lstat(dir.c_str(), &st) ||
        !S_ISDIR(st.st_mode) || st.st_uid != getuid() || (st.st_mode & 0077))
        return {};
    return dir + "/";
}

Slot *writable_slot(GtkWindow *win) {
    if (auto *s = g_object_get_data(G_OBJECT(win), slot_key))
        return static_cast<Slot *>(s);
    auto dir = directory();
    if (dir.empty())
        return nullptr;
    for (int i = 1; i <= max_slots; ++i) {
        auto s = claim(dir + to_string(i) + ".ini");
        struct stat st{};
        if (s && lstat(s->path.c_str(), &st) && errno == ENOENT)
            return attach(win, move(s));
    }
    return nullptr;
}

// The INI format is flat. A preorder stream of split and leaf records encodes
// each tree. Validate every record and bound the total shell count before
// constructing any GTK widgets or launching even the first shell.
using session::Node;
using session::Page;
using session::Snapshot;
using Ini = unique_ptr<GKeyFile, decltype(&g_key_file_unref)>;

bool plain(const string &s, size_t limit) {
    return s.size() <= limit && g_utf8_validate(s.data(), s.size(), nullptr) &&
           none_of(s.begin(), s.end(), [](unsigned char c) { return c < 32 || c == 127; });
}

bool capture(const Tab &tab, GtkWidget *w, vector<Node> &nodes, int depth) {
    if (!w || depth > max_depth)
        return false;
    if (GTK_IS_PANED(w)) {
        auto *split = GTK_PANED(w);
        bool vertical = gtk_orientable_get_orientation(GTK_ORIENTABLE(w)) == GTK_ORIENTATION_VERTICAL;
        auto index = nodes.size();
        nodes.push_back({vertical ? "rows" : "columns", {}, gtk_paned_get_position(split)});
        bool left = capture(tab, gtk_paned_get_start_child(split), nodes, depth + 1);
        bool right = capture(tab, gtk_paned_get_end_child(split), nodes, depth + 1);
        // Collapse a branch if its other half was an external command.
        if (!(left && right))
            nodes.erase(nodes.begin() + index);
        return left || right;
    }
    for (auto &pane : tab.panes) {
        if (pane->root != w || pane->external)
            continue;
        auto path = pane->term->cwd();
        if (!plain(path, 4096) || !path.starts_with('/'))
            path.clear();
        nodes.push_back({pane->mode, move(path), 0, pane.get() == tab.current});
        return true;
    }
    return false;
}

string encode(const Snapshot &pages) {
    Ini ini(g_key_file_new(), g_key_file_unref);
    auto *f = ini.get();
    g_key_file_set_integer(f, "Window", "version", 1);
    g_key_file_set_integer(f, "Window", "tabs", pages.size());
    int tab = 0, node = 0;
    for (auto &page : pages) {
        string name = "Tab " + to_string(++tab);
        auto *key = name.c_str();
        g_key_file_set_string(f, key, "name", page.name.c_str());
        g_key_file_set_boolean(f, key, "active", page.active);
        g_key_file_set_boolean(f, key, "pinned", page.pinned);
        g_key_file_set_boolean(f, key, "marked", page.marked);
        g_key_file_set_boolean(f, key, "zoom", page.zoom);
        for (auto &n : page.nodes) {
            string id = "Node " + to_string(++node);
            g_key_file_set_string(f, id.c_str(), "type", n.type.c_str());
            if (n.type == "columns" || n.type == "rows")
                g_key_file_set_integer(f, id.c_str(), "position", n.position);
            else {
                g_key_file_set_string(f, id.c_str(), "cwd", n.cwd.c_str());
                g_key_file_set_boolean(f, id.c_str(), "active", n.active);
            }
        }
    }
    return ui::take(g_key_file_to_data(f, nullptr, nullptr));
}

// Use the identity and change times of the file we actually read. Hash the
// same bounded bytes passed to the parser, including non-displayed fields.
string version_of(const struct stat &st, const vector<char> &bytes) {
    ostringstream text;
    text << st.st_dev << '-' << st.st_ino << '-' << st.st_mtim.tv_sec << '-' << st.st_mtim.tv_nsec << '-'
         << st.st_ctim.tv_sec << '-' << st.st_ctim.tv_nsec << '-'
         << ui::take(g_compute_checksum_for_data(
                G_CHECKSUM_SHA256, reinterpret_cast<const guchar *>(bytes.data()), bytes.size()));
    return text.str();
}

Snapshot decode(const string &path, string *revision = nullptr) {
    int fd = open(path.c_str(), O_CLOEXEC | O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0)
        return {};
    struct stat st{};
    if (!private_file(fd) || fstat(fd, &st) || st.st_size <= 0 || st.st_size > off_t(max_bytes)) {
        close(fd);
        return {};
    }
    vector<char> data(st.st_size);
    size_t size = 0;
    while (size < data.size()) {
        ssize_t n = read(fd, data.data() + size, data.size() - size);
        if (n == -1 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        size += n;
    }
    struct stat after{};
    bool stable = fstat(fd, &after) == 0 && after.st_nlink == 1 && after.st_size == st.st_size &&
                  after.st_ctim.tv_sec == st.st_ctim.tv_sec && after.st_ctim.tv_nsec == st.st_ctim.tv_nsec;
    close(fd);
    if (!stable || size != data.size() || !g_utf8_validate(data.data(), size, nullptr))
        return {};
    Ini ini(g_key_file_new(), g_key_file_unref);
    auto *f = ini.get();
    if (!g_key_file_load_from_data(f, data.data(), size, G_KEY_FILE_NONE, nullptr) ||
        g_key_file_get_integer(f, "Window", "version", nullptr) != 1)
        return {};
    int count = g_key_file_get_integer(f, "Window", "tabs", nullptr);
    if (count < 1 || count > max_panes)
        return {};
    Snapshot pages;
    int node = 0, panes = 0;
    for (int i = 1; i <= count; ++i) {
        auto &page = pages.emplace_back();
        string name = "Tab " + to_string(i);
        auto *key = name.c_str();
        page.name = ui::take(g_key_file_get_string(f, key, "name", nullptr));
        if (!plain(page.name, 1024))
            return {};
        page.active = g_key_file_get_boolean(f, key, "active", nullptr);
        page.pinned = g_key_file_get_boolean(f, key, "pinned", nullptr);
        page.marked = g_key_file_get_boolean(f, key, "marked", nullptr);
        page.zoom = g_key_file_get_boolean(f, key, "zoom", nullptr);
        auto visit = [&](auto &&self, int depth) -> bool {
            if (depth > max_depth || ++node > 2 * max_panes)
                return false;
            auto &n = page.nodes.emplace_back();
            string id = "Node " + to_string(node);
            n.type = ui::take(g_key_file_get_string(f, id.c_str(), "type", nullptr));
            if (n.type == "rows" || n.type == "columns") {
                n.position = clamp(g_key_file_get_integer(f, id.c_str(), "position", nullptr), 0, 16384);
                return self(self, depth + 1) && self(self, depth + 1);
            }
            if (++panes > max_panes ||
                (n.type != "shell" && n.type != "block" && n.type != "chat" && n.type != "unified"))
                return false;
            n.active = g_key_file_get_boolean(f, id.c_str(), "active", nullptr);
            n.cwd = ui::take(g_key_file_get_string(f, id.c_str(), "cwd", nullptr));
            return plain(n.cwd, 4096) && (n.cwd.empty() || n.cwd.starts_with('/'));
        };
        if (!visit(visit, 0))
            return {};
    }
    // The selected tab can be ineligible for saving, e.g. a private tab.
    // Preview the same fallback that append_layout will actually open.
    if (ranges::none_of(pages, &Page::active))
        pages.front().active = true;
    if (revision)
        *revision = version_of(st, data);
    return pages;
}

// Only inspect completed, unlocked slots. A read-only lookup must not create
// window state or offer a running instance's slot for shell completion.
struct Entry {
    unsigned id;
    string path;
    timespec modified;
    off_t size;
};

vector<Entry> inventory(unsigned filter = 0) {
    vector<Entry> entries;
    auto dir = directory(false);
    if (dir.empty())
        return entries;
    for (unsigned id = 1; id <= max_slots; ++id) {
        if (filter && filter != id)
            continue;
        auto path = dir + to_string(id) + ".ini";
        struct stat st{};
        if (lstat(path.c_str(), &st) || !S_ISREG(st.st_mode) || st.st_uid != getuid() ||
            (st.st_mode & 0077) || st.st_nlink != 1)
            continue;
        int lock = open((path + ".lock").c_str(), O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK | O_RDONLY);
        if (lock >= 0) {
            bool ready = private_file(lock) && flock(lock, LOCK_SH | LOCK_NB) == 0;
            close(lock);
            if (!ready)
                continue;
        } else if (errno != ENOENT)
            continue;
        entries.push_back({id, path, st.st_mtim, st.st_size});
    }
    ranges::sort(entries, [](const Entry &a, const Entry &b) {
        return tie(a.modified.tv_sec, a.modified.tv_nsec, a.id) >
               tie(b.modified.tv_sec, b.modified.tv_nsec, b.id);
    });
    return entries;
}

// decode validated the structure and depth. Only the two fixed split keys and
// "pane" leave the process. In particular, never serialize a node verbatim.
void shape(ostream &out, vector<Node>::const_iterator &next, bool json) {
    const auto &n = *next++;
    if (n.type != "columns" && n.type != "rows") {
        out << (json ? "\"pane\"" : "pane");
        return;
    }
    out << (json ? "{\"" : "") << n.type << (json ? "\":[" : "(");
    shape(out, next, json);
    out << (json ? "," : ", ");
    shape(out, next, json);
    out << (json ? "]}" : ")");
}
} // namespace

int list_windows(bool ids, bool json) {
    auto entries = inventory();
    if (json)
        cout << "{\"windows\":[";
    else if (!ids)
        cout << (entries.empty() ? "No saved windows available.\n"
                                 : "Saved (UTC)             Bytes  Window ID\n");
    for (auto &entry : entries) {
        if (ids)
            cout << entry.id << '\n';
        else if (json) {
            if (&entry != &entries.front())
                cout << ',';
            cout << "{\"id\":\"" << entry.id << "\",\"modified_unix_seconds\":" << entry.modified.tv_sec
                 << ",\"size_bytes\":" << entry.size << "}";
        } else {
            auto *time = g_date_time_new_from_unix_utc(entry.modified.tv_sec);
            auto text = time ? ui::take(g_date_time_format(time, "%Y-%m-%d %H:%M:%S"))
                             : to_string(entry.modified.tv_sec);
            if (time)
                g_date_time_unref(time);
            cout << text << "  " << setw(8) << entry.size << "  " << entry.id << '\n';
        }
    }
    if (json)
        cout << "]}\n";
    return cout.good() ? 0 : 1;
}

int inspect_window(unsigned id, bool json, bool layouts) {
    auto files = inventory(id);
    auto pages = files.empty() ? Snapshot{} : decode(files.front().path);
    if (pages.empty()) {
        if (json)
            cout << "{\"id\":\"" << id << "\",\"window\":null,\"error\":\"unavailable\"}\n";
        else
            cerr << "temper: saved window unavailable\n";
        return 1;
    }
    unsigned total = 0, selected = 1;
    ostringstream counts, trees, details;
    for (size_t i = 0; i < pages.size(); ++i) {
        const auto &page = pages[i];
        if (page.active)
            selected = i + 1;
        unsigned count = (page.nodes.size() + 1) / 2;
        total += count;
        auto next = page.nodes.cbegin();
        if (i) {
            counts << ',';
            trees << ',';
        }
        counts << count;
        if (layouts)
            shape(trees, next, true);
        if (!json) {
            details << "  Tab " << i + 1 << (page.active ? " (selected)" : "") << " · " << count;
            if (count == 1)
                details << " pane";
            else {
                details << " panes · ";
                shape(details, next, false);
            }
            details << '\n';
        }
    }
    if (json) {
        cout << "{\"id\":\"" << id << "\",\"window\":{\"restorable\":true,\"panes_per_tab\":[" << counts.str()
             << "],\"selected_tab\":" << selected << ",\"omitted_layouts\":false,\"conversation\":\"absent\"";
        if (layouts)
            cout << ",\"layouts\":[" << trees.str() << "]";
        cout << "}}\n";
    } else {
        cout << "Window " << id << " · Tabs " << pages.size() << " · Panes " << total << '\n'
             << details.str() << "Restore with temper --restore-window " << id << '\n';
    }
    return 0;
}

struct RestoreRequest {
    unique_ptr<Slot> slot;
    Snapshot pages;
};

shared_ptr<RestoreRequest> request_window(unsigned id, unsigned tab, const char *reviewed) {
    auto files = inventory(id);
    auto s = files.empty() ? nullptr : claim(files.front().path);
    // The parent owns a different slot. Compare again *after* gaining this
    // slot’s lock and restore only from the bytes that passed the check.
    string revision;
    auto pages = s ? decode(s->path, reviewed ? &revision : nullptr) : Snapshot{};
    if (pages.empty())
        throw runtime_error("saved window unavailable");
    if (reviewed && revision != reviewed)
        throw runtime_error("saved window changed since inspection");
    if (tab > pages.size())
        throw runtime_error("requested tab does not exist");
    if (tab) {
        for (auto &page : pages)
            page.active = false;
        pages[tab - 1].active = true;
    }
    auto request = make_shared<RestoreRequest>();
    request->slot = move(s);
    request->pages = move(pages);
    return request;
}

void Window::save_session() {
    if (!launch.session || launch.safe || groups.empty())
        return;
    Snapshot pages;
    int count = 0;
    for (auto &tab : groups) {
        if (tab->privacy)
            continue;
        Page page;
        if (!capture(*tab, gtk_widget_get_first_child(tab->page), page.nodes, 0))
            continue;
        for (auto &n : page.nodes)
            if (n.type != "columns" && n.type != "rows")
                ++count;
        if (count > max_panes)
            break;
        if (plain(tab->custom, 1024))
            page.name = tab->custom;
        page.active = current == tab.get();
        page.pinned = tab->pinned;
        page.marked = tab->marked;
        page.zoom = tab->zoom;
        pages.push_back(move(page));
    }
    if (pages.empty()) {
        if (auto *s = static_cast<Slot *>(g_object_get_data(G_OBJECT(win), slot_key)))
            unlink(s->path.c_str());
        return;
    }
    auto text = encode(pages);
    auto *s = writable_slot(win);
    if (!s || text.size() > max_bytes ||
        !g_file_set_contents_full(s->path.c_str(), text.data(), text.size(), G_FILE_SET_CONTENTS_CONSISTENT,
                                  0600, nullptr))
        g_warning("Could not save the current window's layout");
}

bool Window::restore() {
    if (!launch.restore || !launch.session || launch.safe || !groups.empty())
        return false;
    auto request = launch.request;
    if (!request) {
        for (auto &file : inventory()) {
            auto s = claim(file.path);
            if (!s)
                continue;
            auto pages = decode(file.path);
            if (pages.empty())
                continue;
            request = make_shared<RestoreRequest>();
            request->slot = move(s);
            request->pages = move(pages);
            break;
        }
    }
    if (!request)
        return false;
    attach(win, move(request->slot));
    append_layout(*request, false);
    request->pages.clear();
    return true;
}

vector<SavedWindow> saved_window_list() {
    vector<SavedWindow> result;
    for (const auto &file : inventory()) {
        SavedWindow item;
        item.id = file.id;
        auto pages = decode(file.path, &item.revision);
        if (pages.empty())
            continue;
        g_autoptr(GDateTime) time = g_date_time_new_from_unix_local(file.modified.tv_sec);
        if (time)
            item.modified = ui::take(g_date_time_format(time, "%Y-%m-%d   %H:%M"));
        for (const auto &page : pages) {
            auto &layout = item.pages.emplace_back();
            layout.active = page.active;
            for (const auto &node : page.nodes)
                layout.nodes.push_back(node.type == "columns" ? SavedSplit::Columns
                                       : node.type == "rows"  ? SavedSplit::Rows
                                                              : SavedSplit::Pane);
        }
        result.push_back(move(item));
    }
    return result;
}

string check_saved_window(const SavedWindow &reviewed, unsigned tab) {
    if (!reviewed.id || reviewed.id > max_slots || reviewed.revision.empty())
        return "Refresh and inspect a saved window first.";
    auto files = inventory(reviewed.id);
    if (files.empty())
        return "This window is in use or missing. Refresh the list.";
    string revision;
    auto pages = decode(files.front().path, &revision);
    if (pages.empty() || revision != reviewed.revision || tab > pages.size())
        return "This window changed. Refresh the list and inspect the layout again.";
    return {};
}

namespace {
string start_saved_window(GtkWindow *parent, const string &config, const SavedWindow &reviewed,
                          unsigned tab) {
    if (auto error = check_saved_window(reviewed, tab); !error.empty())
        return error;
    g_autoptr(GSubprocessLauncher) launcher = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_NONE);
    g_subprocess_launcher_setenv(launcher, reviewed_window_env, reviewed.revision.c_str(), true);
    g_autoptr(GError) error = nullptr;
    g_autoptr(GSubprocess) process = g_subprocess_launcher_spawn(
        launcher, &error, "/proc/self/exe", "-c", config.c_str(), "--restore-window",
        to_string(reviewed.id).c_str(), tab ? "--restore-tab" : nullptr, to_string(tab).c_str(), nullptr);
    if (!process)
        return "Could not start Temper. Check the installation and try again.";
    auto *owner = new GWeakRef{};
    g_weak_ref_init(owner, parent);
    g_subprocess_wait_check_async(
        process, nullptr,
        [](GObject *source, GAsyncResult *res, gpointer data) {
            auto *weak = static_cast<GWeakRef *>(data);
            g_autoptr(GtkWindow) parent = GTK_WINDOW(g_weak_ref_get(weak));
            g_weak_ref_clear(weak);
            delete weak;
            if (!g_subprocess_wait_check_finish(G_SUBPROCESS(source), res, nullptr) && parent &&
                gtk_widget_get_visible(GTK_WIDGET(parent))) {
                g_autoptr(GtkAlertDialog) alert =
                    gtk_alert_dialog_new("The saved window process exited with an error.");
                gtk_alert_dialog_set_detail(
                    alert,
                    "Refresh Saved windows and check whether the layout changed or is already in use.");
                gtk_alert_dialog_show(alert, parent);
            }
        },
        owner);
    return {};
}
} // namespace

void Window::saved_windows() {
    if (closing || launch.safe)
        return;
    saved_windows_dialog(
        win, saved_window_list,
        [this](const SavedWindow &reviewed, unsigned tab) {
            return start_saved_window(win, launch.config, reviewed, tab);
        },
        [this] { import_session(); });
}

void Window::import_session() {
    if (launch.safe || closing)
        return;
    session::choose_layout(win, [this](session::Preview preview) {
        if (launch.safe || closing)
            return;
        size_t count = preview.panes;
        for (const auto &tab : groups)
            count += tab->panes.size();
        if (count > max_panes)
            return notify("The combined window would exceed 64 panes. Close some panes and try again.");
        RestoreRequest request;
        request.pages = move(preview.pages);
        append_layout(request, true);
        dirty = true;
    });
}

void Window::append_layout(const RestoreRequest &request, bool imported) {
    Tab *selected = nullptr;
    for (const auto &page : request.pages) {
        auto *tab = make_tab();
        tab->custom = page.name;
        tab->pinned = page.pinned;
        tab->marked = page.marked;
        tab->privacy = page.privacy;
        if (!selected || page.active)
            selected = tab;
        auto node = page.nodes.begin();
        auto build_tree = [&](auto &&self) -> GtkWidget * {
            auto &n = *node++;
            if (n.type == "rows" || n.type == "columns") {
                auto orientation = n.type == "rows" ? GTK_ORIENTATION_VERTICAL : GTK_ORIENTATION_HORIZONTAL;
                auto *split = ui::styled(ui::expand(gtk_paned_new(orientation), true), "split");
                gtk_paned_set_start_child(GTK_PANED(split), self(self));
                gtk_paned_set_end_child(GTK_PANED(split), self(self));
                if (n.position > 0)
                    gtk_paned_set_position(GTK_PANED(split), n.position);
                return split;
            }
            error_code ec;
            auto dir = n.cwd;
            if (!imported && (!filesystem::is_directory(dir, ec) || access(dir.c_str(), X_OK)))
                dir = launch.cwd;
            auto *p = make_pane(tab, imported || launch.mode.empty() ? n.type : launch.mode, dir, {});
            if (n.active)
                tab->current = p;
            return p->root;
        };
        ui::add(tab->page, build_tree(build_tree));
        focus(tab->current, false);
        if (page.zoom && tab->panes.size() > 1)
            zoom();
    }
    if (imported)
        stable_partition(groups.begin(), groups.end(), [](const auto &tab) { return tab->pinned; });
    focus(selected->current);
}
} // namespace temper
