#include "sftp.hpp"
#include "ui.hpp"
#include <algorithm>
#include <arpa/inet.h>
#include <charconv>
#include <memory>
#include <set>

namespace temper::sftp {
namespace {
using std::string;
using std::string_view;
using namespace ui;
template <typename T> using Ref = std::unique_ptr<T, decltype(&g_object_unref)>;
template <typename T> Ref<T> own(T *p) {
    return Ref<T>(p, g_object_unref);
}

bool printable(string_view value, bool lines = false) {
    if (value.empty())
        return true;
    if (!g_utf8_validate(value.data(), value.size(), nullptr))
        return false;
    for (auto p = value.data(); p < value.data() + value.size(); p = g_utf8_next_char(p)) {
        auto c = g_utf8_get_char(p);
        if (lines &&
            (c == '\n' || c == '\t' || (c == '\r' && p + 1 < value.data() + value.size() && p[1] == '\n')))
            continue;
        if (g_unichar_iscntrl(c) || c == 0x2028 || c == 0x2029 || g_unichar_type(c) == G_UNICODE_FORMAT)
            return false;
    }
    return true;
}
bool component(string_view name) {
    return !name.empty() && name.size() <= 255 && name != "." && name != ".." &&
           name.find('/') == string_view::npos && printable(name);
}
string join(const string &parent, const string &name) {
    return parent == "/" ? parent + name : parent + "/" + name;
}
constexpr auto attributes = "standard::name,standard::type,standard::is-symlink,standard::size";
GFileType file_type(GFileInfo *info) {
    return g_file_info_get_is_symlink(info) ? G_FILE_TYPE_SYMBOLIC_LINK : g_file_info_get_file_type(info);
}
Result failure(string message) {
    Result r;
    r.error = std::move(message);
    return r;
}
} // namespace

bool valid_path(const string &path) {
    if (path == "/")
        return true;
    if (!path.starts_with('/') || path.size() > 4096)
        return false;
    string_view rest(path);
    do {
        rest.remove_prefix(1);
        auto slash = rest.find('/');
        if (!component(rest.substr(0, slash)))
            return false;
        if (slash == string_view::npos)
            break;
        rest.remove_prefix(slash);
    } while (!rest.empty());
    return true;
}

std::optional<string> root_uri(const string &address, const string &port) {
    auto token = [](const string &s) {
        return !s.empty() && s[0] != '-' && std::ranges::all_of(s, [](unsigned char c) {
            return g_ascii_isalnum(c) || c == '.' || c == '-' || c == '_';
        });
    };
    if (address.size() > 512 || address.find('\0') != string::npos)
        return {};
    auto at = address.find('@');
    string host = address, user;
    if (at != string::npos) {
        user = address.substr(0, at);
        if (!token(user))
            return {};
        host = address.substr(at + 1);
    }
    in6_addr addr{};
    if (!token(host) && inet_pton(AF_INET6, host.c_str(), &addr) != 1)
        return {};
    unsigned number = 0;
    if (!port.empty()) {
        auto r = std::from_chars(port.data(), port.data() + port.size(), number);
        if (r.ec != std::errc{} || r.ptr != port.data() + port.size() || !number || number > 65535)
            return {};
    }
    return take(g_uri_join(G_URI_FLAGS_NONE, "sftp", user.empty() ? nullptr : user.c_str(), host.c_str(),
                           number ? int(number) : -1, "/", nullptr, nullptr));
}

Result read(GFile *file, bool preview, GCancellable *stop) {
    constexpr auto flags = G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS;
    auto info = own(g_file_query_info(file, attributes, flags, stop, nullptr));
    if (!info)
        return failure("Cannot inspect this path. Check access and retry.");
    const auto type = file_type(info.get());
    Result result;
    if (preview) {
        if (type != G_FILE_TYPE_REGULAR)
            return failure("Only regular files can be previewed.");
        if (g_file_info_get_size(info.get()) > goffset(max_text))
            return failure("File exceeds 256 KiB.");
        auto stream = own(g_file_read(file, stop, nullptr));
        if (!stream)
            return failure("Cannot open this file for reading.");
        // An earlier stat may have gone stale. Cap the actual transfer independently.
        result.text.resize(max_text + 1);
        gsize count = 0;
        if (!g_input_stream_read_all(G_INPUT_STREAM(stream.get()), result.text.data(), result.text.size(),
                                     &count, stop, nullptr))
            return failure("File read failed. Retry to get a complete snapshot.");
        if (count > max_text)
            return failure("File exceeds 256 KiB.");
        result.text.resize(count);
        if (!printable(result.text, true))
            return failure("Only plain UTF-8 text is supported.");
        return result;
    }
    if (type != G_FILE_TYPE_DIRECTORY)
        return failure("This path is not a directory.");
    auto scan = own(g_file_enumerate_children(file, attributes, flags, stop, nullptr));
    if (!scan)
        return failure("Cannot list this folder. Check permissions.");
    std::set<string> unique;
    for (size_t i = 0; i <= max_rows; ++i) {
        GError *error = nullptr;
        auto entry = own(g_file_enumerator_next_file(scan.get(), stop, &error));
        if (error) {
            g_error_free(error);
            return failure("Directory listing interrupted. Retry to refresh.");
        }
        if (!entry)
            break;
        if (i == max_rows) {
            result.truncated = true;
            break;
        }
        auto *name = g_file_info_get_name(entry.get());
        if (!name || !component(name)) {
            ++result.skipped;
            continue;
        }
        if (!unique.emplace(name).second)
            return failure("Ambiguous directory listing.");
        result.entries.push_back({name, file_type(entry.get())});
    }
    std::ranges::sort(result.entries, [](const Entry &a, const Entry &b) {
        const bool left = a.type == G_FILE_TYPE_DIRECTORY, right = b.type == G_FILE_TYPE_DIRECTORY;
        return left == right ? a.name < b.name : left;
    });
    return result;
}

namespace {
struct Browser : std::enable_shared_from_this<Browser> {
    GtkWindow *window{};
    GtkWidget *controls{}, *path{}, *filter{}, *hidden{}, *list{}, *status{}, *retry{}, *previous{}, *next{};
    GtkWidget *upload{}, *cancel{}, *notice{};
    Ref<GFile> root{nullptr, g_object_unref};
    Ref<GCancellable> stop = own(g_cancellable_new());
    Ref<GCancellable> copying{nullptr, g_object_unref};
    bool mounted = false, busy = false, closed = false, restore_path = false;
    string server, current = "/", home = "/", pending = "/";
    std::vector<string> history;
    int index = -1;
    Result listing;
    bool retry_file = false;
    int retry_index = -1;

    ~Browser() { close(); }
    void close() {
        closed = true;
        g_cancellable_cancel(stop.get());
        if (copying)
            g_cancellable_cancel(copying.get());
    }

    void message(const string &msg) { gtk_label_set_text(GTK_LABEL(status), msg.c_str()); }
    void set_busy(bool loading) {
        busy = loading;
        // A path submitted with Return still owns the editable's input method.
        // Let it receive focus-out before disabling the whole toolbar.
        if (busy) {
            auto *focus = gtk_window_get_focus(window);
            restore_path = focus && (focus == path || gtk_widget_is_ancestor(focus, path));
            if (focus && gtk_widget_is_ancestor(focus, controls))
                gtk_window_set_focus(window, nullptr);
        }
        gtk_widget_set_sensitive(controls, !busy && mounted);
        gtk_widget_set_sensitive(upload, index >= 0);
        visible(retry, false);
        if (!busy && mounted && std::exchange(restore_path, false))
            gtk_widget_grab_focus(path);
    }
    void fail(const string &msg) {
        set_busy(false);
        message(msg);
        visible(retry, true);
    }
    void mount() {
        set_busy(true);
        message("Connecting with the system SFTP backend…");
        // No mount operation means no password UI, no saved credentials, and
        // no automatic acceptance of a host key. The mount is managed by GIO.
        using Weak = std::weak_ptr<Browser>;
        g_file_mount_enclosing_volume(
            root.get(), G_MOUNT_MOUNT_NONE, nullptr, stop.get(),
            [](GObject *source, GAsyncResult *result, gpointer data) {
                std::unique_ptr<Weak> weak(static_cast<Weak *>(data));
                GError *error = nullptr;
                bool ok = g_file_mount_enclosing_volume_finish(G_FILE(source), result, &error);
                ok = ok || g_error_matches(error, G_IO_ERROR, G_IO_ERROR_ALREADY_MOUNTED);
                g_clear_error(&error);
                auto view = weak->lock();
                if (!view || view->closed)
                    return;
                if (!ok)
                    return view->fail(
                        "Cannot mount. Verify the host and sign in with the system file manager first.");
                view->mounted = true;
                view->busy = false;
                view->request("/", false, -1, true);
            },
            new Weak(weak_from_this()));
    }

    struct Job {
        std::weak_ptr<Browser> view;
        string target;
        bool preview;
        int history_index;
        bool initial;
        Result result;
    };
    void request(string target, bool preview = false, int history_index = -1, bool initial = false) {
        if (closed || busy || !mounted)
            return;
        visible(notice, false);
        if (!valid_path(target))
            return message("Enter an absolute path with no dot segments or control characters.");
        pending = target;
        retry_file = preview;
        retry_index = history_index;
        set_busy(true);
        message(preview ? "Reading text…" : "Loading directory…");
        auto *task = g_task_new(
            root.get(), stop.get(),
            [](GObject *, GAsyncResult *result, gpointer) {
                auto *t = G_TASK(result);
                auto *j = static_cast<Job *>(g_task_get_task_data(t));
                auto view = j->view.lock();
                if (!view || view->closed || !g_task_propagate_boolean(t, nullptr))
                    return;
                if (j->initial)
                    view->home = j->target;
                if (!j->result.error.empty()) {
                    view->pending = j->target;
                    gtk_editable_set_text(GTK_EDITABLE(view->path), view->current.c_str());
                    return view->fail(j->result.error);
                }
                view->set_busy(false);
                if (j->preview) {
                    view->message("Read-only snapshot");
                    return view->show_text(j->target, j->result.text);
                }
                view->current = j->target;
                if (j->history_index >= 0)
                    view->index = j->history_index;
                else if (view->history.empty() || view->history[view->index] != j->target) {
                    view->history.resize(view->index + 1);
                    view->history.push_back(j->target);
                    if (view->history.size() > 50)
                        view->history.erase(view->history.begin());
                    view->index = int(view->history.size()) - 1;
                }
                gtk_widget_set_sensitive(view->previous, view->index > 0);
                gtk_widget_set_sensitive(view->next, view->index + 1 < int(view->history.size()));
                gtk_widget_set_sensitive(view->upload, true);
                gtk_editable_set_text(GTK_EDITABLE(view->path), j->target.c_str());
                view->listing = std::move(j->result);
                view->render();
            },
            nullptr);
        g_task_set_task_data(
            task, new Job{weak_from_this(), std::move(target), preview, history_index, initial, {}},
            [](gpointer data) { delete static_cast<Job *>(data); });
        g_task_run_in_thread(task, [](GTask *task, gpointer source, gpointer data, GCancellable *cancel) {
            auto *j = static_cast<Job *>(data);
            auto *root = G_FILE(source);
            if (j->initial) {
                auto mount = own(g_file_find_enclosing_mount(root, cancel, nullptr));
                if (mount) {
                    auto location = own(g_mount_get_default_location(mount.get()));
                    string candidate = "/" + take(g_file_get_relative_path(root, location.get()));
                    if (valid_path(candidate))
                        j->target = candidate;
                }
            }
            auto file = own(g_file_resolve_relative_path(root, j->target.c_str() + 1));
            if (!g_file_equal(root, file.get()) && !g_file_has_prefix(file.get(), root))
                j->result = failure("The path is outside this SFTP connection.");
            else
                j->result = read(file.get(), j->preview, cancel);
            g_task_return_boolean(task, true);
        });
        g_object_unref(task);
    }
    void show_text(const string &name, const string &text) {
        auto *body = pad(column(8), 12);
        auto *d = dialog(window, "SFTP · Read-only preview", 760, 520, body);
        auto *line = add(body, row());
        auto *title = add(line, expand(label(name)));
        gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_MIDDLE);
        gtk_widget_set_tooltip_text(title, name.c_str());
        add(line, button("Copy path", [title, name] { copy(title, name); }));
        add(line, button("Copy text", [title, text] { copy(title, text); }));
        auto *area = gtk_text_view_new();
        gtk_text_view_set_monospace(GTK_TEXT_VIEW(area), true);
        gtk_text_view_set_editable(GTK_TEXT_VIEW(area), false);
        gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(area), GTK_WRAP_WORD_CHAR);
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(area)), text.c_str(), text.size());
        add(body, scroll(area));
        gtk_window_present(d);
    }

    struct CopyJob {
        std::weak_ptr<Browser> view;
        Ref<GFile> local, remote;
        bool uploading;
        Transfer result;
    };
    void start_copy(bool uploading, const string &local, const string &remote) {
        if (closed || busy || !mounted || index < 0)
            return;
        auto file = own(g_file_resolve_relative_path(root.get(), remote.c_str() + 1));
        if (!g_file_has_prefix(file.get(), root.get()) ||
            take(g_file_get_relative_path(root.get(), file.get())) != remote.substr(1))
            return message("Cannot verify this path on the selected SFTP server.");
        set_busy(true);
        visible(cancel, true);
        gtk_widget_set_sensitive(cancel, true);
        message(uploading ? "Uploading one file…" : "Downloading one file…");
        copying = own(g_cancellable_new());
        auto *task = g_task_new(
            root.get(), copying.get(),
            [](GObject *, GAsyncResult *result, gpointer) {
                auto *t = G_TASK(result);
                auto *job = static_cast<CopyJob *>(g_task_get_task_data(t));
                auto b = job->view.lock();
                if (!b || b->closed || b->copying.get() != g_task_get_cancellable(t))
                    return;
                b->copying.reset();
                visible(b->cancel, false);
                b->set_busy(false);
                b->message("");
                auto text = job->result.error;
                if (text.empty()) {
                    text = (job->uploading ? "Uploaded " : "Downloaded ") +
                           std::to_string(job->result.bytes) + " bytes.";
                    if (job->uploading)
                        b->request(b->current);
                }
                gtk_label_set_text(GTK_LABEL(b->notice), text.c_str());
                visible(b->notice, true);
            },
            nullptr);
        // Report the actual close result even when a late cancel races success.
        g_task_set_check_cancellable(task, false);
        g_task_set_task_data(
            task,
            new CopyJob{
                weak_from_this(), own(g_file_new_for_path(local.c_str())), std::move(file), uploading, {}},
            [](gpointer data) { delete static_cast<CopyJob *>(data); });
        g_task_run_in_thread(task, [](GTask *t, gpointer, gpointer data, GCancellable *stop) {
            auto *job = static_cast<CopyJob *>(data);
            auto *from = job->local.get(), *to = job->remote.get();
            if (!job->uploading)
                std::swap(from, to);
            job->result = transfer(from, to, stop);
            g_task_return_boolean(t, true);
        });
        g_object_unref(task);
    }

    void confirm_copy(bool uploading, const string &local, const string &remote) {
        auto *box = pad(column(10), 16);
        auto *d = dialog(window, uploading ? "Upload one file?" : "Download one file?", 560, 370, box);
        auto *details = column(6);
        add(box, scroll(details));
        auto show = [details](const char *title, const string &value) {
            add(details, label(title, "dim-label"));
            auto *text = GTK_LABEL(add(details, label(value, "monospace")));
            gtk_label_set_ellipsize(text, PANGO_ELLIPSIZE_NONE);
            gtk_label_set_wrap(text, true);
            gtk_label_set_wrap_mode(text, PANGO_WRAP_CHAR);
            gtk_label_set_selectable(text, true);
        };
        show("SFTP server", server);
        show(uploading ? "Local source" : "Local destination", local);
        show(uploading ? "Remote destination" : "Remote source", remote);
        auto *warning =
            GTK_LABEL(add(box, label("One regular file up to 16 MiB. Existing files are never overwritten. "
                                     "Cancelling a write may leave an incomplete new file.")));
        gtk_label_set_ellipsize(warning, PANGO_ELLIPSIZE_NONE);
        gtk_label_set_wrap(warning, true);
        auto *actions = add(box, row());
        add(actions, expand(label("")));
        auto *back = add(actions, button("Cancel", [d] { gtk_window_destroy(d); }));
        auto open = std::make_shared<bool>(true);
        connect(GTK_WIDGET(d), "unmap", [open] { *open = false; });
        add(actions, button(uploading ? "Upload" : "Download",
                            [weak = weak_from_this(), d, open, uploading, local, remote, folder = current] {
                                if (!std::exchange(*open, false))
                                    return;
                                gtk_window_destroy(d);
                                if (auto b = weak.lock(); b && b->current == folder)
                                    b->start_copy(uploading, local, remote);
                            }));
        gtk_window_present(d);
        gtk_widget_grab_focus(back);
    }

    void choose(bool uploading, const string &remote) {
        if (closed || busy || !mounted || index < 0)
            return;
        if (current != gtk_editable_get_text(GTK_EDITABLE(path)))
            return message("Open the folder in the path bar before transferring a file.");
        visible(notice, false);
        set_busy(true);
        message(uploading ? "Choose one local file." : "Choose a local destination folder.");
        struct Choice {
            std::weak_ptr<Browser> view;
            bool uploading;
            string remote;
        };
        auto *choice = new Choice{weak_from_this(), uploading, remote};
        auto done = +[](GObject *source, GAsyncResult *result, gpointer data) {
            std::unique_ptr<Choice> c(static_cast<Choice *>(data));
            auto *dialog = GTK_FILE_DIALOG(source);
            g_autoptr(GError) error = nullptr;
            auto file = own(c->uploading ? gtk_file_dialog_open_finish(dialog, result, &error)
                                         : gtk_file_dialog_select_folder_finish(dialog, result, &error));
            auto b = c->view.lock();
            if (!b || b->closed)
                return;
            b->set_busy(false);
            if (!file)
                return b->message(g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED)
                                      ? "Selection cancelled."
                                      : "Could not select a local path.");
            if (!g_file_is_native(file.get()) || !g_file_has_uri_scheme(file.get(), "file"))
                return b->message("Choose a local filesystem path.");
            auto local = take(g_file_get_path(file.get()));
            auto remote = c->remote;
            if (!valid_path(local) || !valid_path(remote))
                return b->message("Unsupported path. Check names and length.");
            if (c->uploading)
                remote = join(remote, local.substr(local.rfind('/') + 1));
            else
                local = join(local, remote.substr(remote.rfind('/') + 1));
            if (!valid_path(local) || !valid_path(remote) || local == "/" || remote == "/")
                return b->message("Choose a valid file path up to 4,096 bytes.");
            b->message("");
            b->confirm_copy(c->uploading, local, remote);
        };
        g_autoptr(GtkFileDialog) dialog = gtk_file_dialog_new();
        gtk_file_dialog_set_title(dialog, uploading ? "Choose file to upload" : "Choose download folder");
        if (uploading)
            gtk_file_dialog_open(dialog, window, stop.get(), done, choice);
        else
            gtk_file_dialog_select_folder(dialog, window, stop.get(), done, choice);
    }
    void render() {
        clear(list);
        auto query = take(g_utf8_casefold(gtk_editable_get_text(GTK_EDITABLE(filter)), -1));
        bool show_hidden = gtk_check_button_get_active(GTK_CHECK_BUTTON(hidden));
        size_t shown = 0;
        for (auto &e : listing.entries) {
            if (!show_hidden && e.name.starts_with('.'))
                continue;
            if (!query.empty() && take(g_utf8_casefold(e.name.c_str(), -1)).find(query) == string::npos)
                continue;
            auto *line = add(list, row(4));
            const bool folder = e.type == G_FILE_TYPE_DIRECTORY;
            const bool regular = e.type == G_FILE_TYPE_REGULAR;
            auto full = join(current, e.name);
            auto *go = add(
                line, expand(styled(button("", [this, full, regular] { request(full, regular); }), "flat")));
            auto *item = row(8);
            add(item, gtk_image_new_from_icon_name(folder    ? "folder-symbolic"
                                                   : regular ? "text-x-generic-symbolic"
                                                             : "emblem-unreadable-symbolic"));
            add(item, expand(label(e.name)));
            gtk_button_set_child(GTK_BUTTON(go), item);
            gtk_widget_set_tooltip_text(go, (folder    ? "Open folder"
                                             : regular ? "Preview UTF-8 text"
                                                       : "Links and special files cannot be opened"));
            gtk_widget_set_sensitive(go, (regular || folder) && valid_path(full));
            if (regular && valid_path(full))
                add(line, icon("folder-download-symbolic", "Download to a local folder…",
                               [this, full] { choose(false, full); }));
            add(line, icon("edit-copy-symbolic", "Copy remote path", [this, full] {
                    if (valid_path(full))
                        copy(list, full);
                }));
            ++shown;
        }
        auto summary = std::to_string(shown) + " shown";
        if (listing.truncated)
            summary += "  ·  Only the first 4,096 entries were read";
        if (listing.skipped)
            summary += "  ·  " + std::to_string(listing.skipped) + " unsafe names omitted";
        message(summary);
    }

    void build(GtkWindow *parent, const string &address) {
        server = address;
        auto *body = pad(column(8), 12);
        window = dialog(parent, "SFTP · Browse remote files", 660, 520, body);
        add(body,
            label(address + "   ·   UTF-8 preview up to 256 KiB   ·   Transfer up to 16 MiB", "caption"));
        controls = add(body, expand(column(8), true));
        auto *nav = add(controls, row(4));
        previous = add(nav, icon("go-previous-symbolic", "Back", [this] {
                           if (index > 0)
                               request(history[index - 1], false, index - 1);
                       }));
        next = add(nav, icon("go-next-symbolic", "Forward", [this] {
                       if (index + 1 < int(history.size()))
                           request(history[index + 1], false, index + 1);
                   }));
        add(nav, icon("go-up-symbolic", "Parent folder",
                      [this] { request(current.substr(0, std::max<size_t>(1, current.rfind('/')))); }));
        add(nav, icon("go-home-symbolic", "Home", [this] { request(home); }));
        path = add(nav, expand(gtk_entry_new()));
        gtk_entry_set_placeholder_text(GTK_ENTRY(path), "Absolute remote path");
        connect(path, "activate", [this] { request(gtk_editable_get_text(GTK_EDITABLE(path))); });
        add(nav, icon("view-refresh-symbolic", "Refresh  F5", [this] { request(current); }));
        add(nav, icon("edit-copy-symbolic", "Copy current directory", [this] { copy(path, current); }));
        auto *find = add(controls, row());
        filter = add(find, expand(gtk_search_entry_new()));
        gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(filter), "Filter this folder");
        hidden = add(find, gtk_check_button_new_with_label("Show hidden"));
        upload =
            add(find,
                button("Upload…", [this] { choose(true, current); }, "Upload one local file to this folder"));
        list = column(2);
        add(controls, scroll(list));
        connect(filter, "search-changed", [this] {
            if (!busy)
                render();
        });
        connect(hidden, "toggled", [this] { render(); });
        notice = add(body, label(""));
        gtk_label_set_ellipsize(GTK_LABEL(notice), PANGO_ELLIPSIZE_NONE);
        gtk_label_set_wrap(GTK_LABEL(notice), true);
        visible(notice, false);
        auto *foot = add(body, row(6));
        status = add(foot, expand(label("", "caption")));
        cancel = add(foot, button("Cancel transfer", [this] {
                         if (copying) {
                             gtk_widget_set_sensitive(cancel, false);
                             message("Cancelling transfer…");
                             g_cancellable_cancel(copying.get());
                         }
                     }));
        visible(cancel, false);
        retry = add(foot, button("Retry", [this] {
                        if (mounted)
                            request(pending, retry_file, retry_index);
                        else
                            mount();
                    }));
        auto *keys = gtk_event_controller_key_new();
        g_signal_connect(keys, "key-pressed",
                         G_CALLBACK(+[](GtkEventControllerKey *, guint k, guint, GdkModifierType mods,
                                        Browser *b) -> gboolean {
                             const auto mask = mods & gtk_accelerator_get_default_mod_mask();
                             if (k == GDK_KEY_F5 && !mask)
                                 b->request(b->current);
                             else if (k == GDK_KEY_l && mask == GDK_CONTROL_MASK)
                                 gtk_widget_grab_focus(b->path);
                             else
                                 return false;
                             return true;
                         }),
                         this);
        gtk_widget_add_controller(GTK_WIDGET(window), keys);
        connect(GTK_WIDGET(window), "unrealize", [weak = weak_from_this()] {
            if (auto b = weak.lock())
                b->close();
        });
        g_object_set_data_full(G_OBJECT(window), "temper-sftp",
                               new std::shared_ptr<Browser>(shared_from_this()),
                               [](gpointer data) { delete static_cast<std::shared_ptr<Browser> *>(data); });
        gtk_window_present(window);
        mount();
    }
};
} // namespace

void browse(GtkWindow *parent, const string &address, const string &port) {
    auto uri = root_uri(address, port);
    if (!uri)
        return;
    auto view = std::make_shared<Browser>();
    view->root = own(g_file_new_for_uri(uri->c_str()));
    view->build(parent, address + (port.empty() ? "" : "   port " + port));
}
} // namespace temper::sftp
