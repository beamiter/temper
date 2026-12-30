#include "files.hpp"
#include "notebook.hpp"
#include <algorithm>
#include <atomic>
#include <charconv>
#include <fcntl.h>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace temper {
namespace {
namespace fs = std::filesystem;
using std::string;
using std::to_string;

GtkWidget *box(bool vertical = false) {
    return gtk_box_new(vertical ? GTK_ORIENTATION_VERTICAL : GTK_ORIENTATION_HORIZONTAL, 5);
}
GtkWidget *add(GtkWidget *parent, GtkWidget *child, bool expand = false) {
    gtk_box_append(GTK_BOX(parent), child);
    if (expand)
        gtk_widget_set_hexpand(child, true);
    return child;
}
GtkWidget *button(GtkWidget *parent, const char *label, std::function<void()> action) {
    using Action = std::function<void()>;
    auto *b = add(parent, gtk_button_new_with_label(label));
    g_signal_connect_data(b, "clicked", G_CALLBACK(+[](GtkButton *, gpointer p) {
                              auto fn = *static_cast<Action *>(p); // callback may remove this button
                              fn();
                          }),
                          new Action(std::move(action)),
                          [](gpointer p, GClosure *) { delete static_cast<Action *>(p); }, {});
    return b;
}
GtkWidget *entry(GtkWidget *row, const char *hint) {
    auto *e = add(row, gtk_entry_new(), true);
    gtk_entry_set_placeholder_text(GTK_ENTRY(e), hint);
    return e;
}
string fold(const string &s) {
    auto *data = g_utf8_casefold(s.c_str(), -1);
    string result(data);
    g_free(data);
    return result;
}
bool unsafe(gunichar c) {
    return g_unichar_iscntrl(c) || c == 0x2028 || c == 0x2029 || g_unichar_type(c) == G_UNICODE_FORMAT;
}
bool valid_path(const string &path) {
    if (!path.starts_with('/') || !g_utf8_validate(path.data(), path.size(), nullptr))
        return false;
    for (auto p = path.c_str(); *p; p = g_utf8_next_char(p))
        if (unsafe(g_utf8_get_char(p)))
            return false;
    for (const auto &part : fs::path(path))
        if (part == "..")
            return false;
    return true;
}

// Work on immutable input off the GTK thread. Only deliver to a live view.
template <class T>
void background(GtkWidget *owner, std::function<T()> work, std::function<void(T)> deliver) {
    struct Job {
        GWeakRef owner;
        std::function<T()> work;
        std::function<void(T)> deliver;
        ~Job() { g_weak_ref_clear(&owner); }
    };
    auto *job = new Job{{}, std::move(work), std::move(deliver)};
    g_weak_ref_init(&job->owner, owner);
    auto *task = g_task_new(
        nullptr, nullptr,
        [](GObject *, GAsyncResult *res, gpointer) {
            auto *j = static_cast<Job *>(g_task_get_task_data(G_TASK(res)));
            std::unique_ptr<T> value(static_cast<T *>(g_task_propagate_pointer(G_TASK(res), nullptr)));
            if (auto *widget = g_weak_ref_get(&j->owner)) {
                if (gtk_widget_get_first_child(GTK_WIDGET(widget)))
                    j->deliver(std::move(*value));
                g_object_unref(widget);
            }
        },
        nullptr);
    g_task_set_task_data(task, job, [](gpointer p) { delete static_cast<Job *>(p); });
    g_task_run_in_thread(task, [](GTask *t, gpointer, gpointer p, GCancellable *) {
        auto *j = static_cast<Job *>(p);
        g_task_return_pointer(t, new T(j->work()), [](gpointer q) { delete static_cast<T *>(q); });
    });
    g_object_unref(task);
}

struct Fd {
    int fd;
    ~Fd() {
        if (fd >= 0)
            close(fd);
    }
};
// O_PATH does not open a device or wait for a writer on a FIFO. Follow no
// symlinks, even in parent directories, and keep the same inode for the read.
int lookup(const string &path) {
    Fd dir{open("/", O_PATH | O_DIRECTORY | O_CLOEXEC)};
    for (const auto &part : fs::path(path).relative_path()) {
        int next = openat(dir.fd, part.c_str(), O_PATH | O_NOFOLLOW | O_CLOEXEC);
        if (next < 0)
            return -1;
        close(dir.fd);
        dir.fd = next;
    }
    return std::exchange(dir.fd, -1);
}

struct Source {
    string text, error;
    // Buffer offset of every original scalar, plus a sentinel.
    std::vector<int> offsets;
    std::shared_ptr<GdkPixbuf> image;
};
Source read_source(const string &path) {
    Source result;
    auto fail = [&](const char *error) {
        result.error = error;
        return std::move(result);
    };
    Fd ref{lookup(path)};
    struct stat st{};
    if (fstat(ref.fd, &st) || !S_ISREG(st.st_mode))
        return fail("Choose a local regular file without symlinks.");
    string ext = fold(fs::path(path).extension().string());
    bool image = ext == ".png" || ext == ".jpg" || ext == ".jpeg";
    size_t limit = image ? 4 * 1024 * 1024 : 256 * 1024;
    if (st.st_size > static_cast<off_t>(limit))
        return fail("Preview limit is 256 KiB for text, 4 MiB for images.");
    Fd file{open(("/proc/self/fd/" + to_string(ref.fd)).c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK)};
    string input(limit + 1, 0);
    size_t size = 0;
    while (size <= limit) {
        auto n = read(file.fd, input.data() + size, input.size() - size);
        if (n < 0)
            return fail("File could not be read.");
        if (n == 0)
            break;
        size += n;
    }
    if (size > limit)
        return fail("File exceeds preview limit.");
    input.resize(size);
    if (image) {
        auto *loader = gdk_pixbuf_loader_new_with_type(ext == ".png" ? "png" : "jpeg", nullptr);
        if (!loader)
            return fail("Image codec unavailable.");
        bool valid = false;
        g_signal_connect(loader, "size-prepared",
                         G_CALLBACK(+[](GdkPixbufLoader *l, int w, int h, gpointer p) {
                             if (w > 0 && h > 0 && w <= 4096 && h <= 4096 && w * h <= 4194304)
                                 *static_cast<bool *>(p) = true;
                             else
                                 gdk_pixbuf_loader_set_size(l, 1, 1);
                         }),
                         &valid);
        bool ok =
            gdk_pixbuf_loader_write(loader, reinterpret_cast<const guchar *>(input.data()), size, nullptr);
        if (gdk_pixbuf_loader_close(loader, nullptr) && ok && valid) {
            auto *pix = gdk_pixbuf_loader_get_pixbuf(loader);
            if (pix)
                result.image.reset(GDK_PIXBUF(g_object_ref(pix)), g_object_unref);
        }
        g_object_unref(loader);
        if (!result.image)
            return fail("Unsupported or oversized image (4 megapixels maximum).");
        return result;
    }
    if (!g_utf8_validate(input.data(), size, nullptr))
        return fail("Preview requires UTF-8 text without NUL.");
    int offset = 0;
    for (auto p = input.c_str(); *p; p = g_utf8_next_char(p)) {
        if (*p == '\r' && p[1] == '\n')
            continue;
        result.offsets.push_back(offset);
        auto c = g_utf8_get_char(p);
        if (c != '\n' && c != '\t' && unsafe(c)) {
            char escaped[20];
            int n = g_snprintf(escaped, sizeof escaped, "\\u{%04X}", c);
            result.text += escaped;
            offset += n;
        } else {
            result.text.append(p, g_utf8_next_char(p) - p);
            ++offset;
        }
    }
    result.offsets.push_back(offset);
    return result;
}

struct Preview {
    GtkWidget *window{}, *go{}, *bar{}, *find{}, *match_case{}, *word{}, *message{}, *view{}, *scroll{},
        *picture{}, *read{}, *tools{}, *zoom_bar{};
    GtkTextBuffer *buffer{};
    string path;
    bool approved = false;
    int line = 1, last = 1, column = 0;
    Source data;
    double zoom = 0, drag_x = 0, drag_y = 0;
    std::vector<std::pair<int, int>> hits;

    void status(const string &s) { gtk_label_set_text(GTK_LABEL(message), s.c_str()); }
    void clip(const string &s) {
        gdk_clipboard_set_text(gtk_widget_get_clipboard(window), s.c_str());
        status("Copied");
    }
    GtkTextIter at(int offset) {
        GtkTextIter it;
        gtk_text_buffer_get_iter_at_offset(buffer, &it, offset);
        return it;
    }
    GtkTextIter start(int row) {
        GtkTextIter it;
        gtk_text_buffer_get_iter_at_line(buffer, &it, row - 1);
        return it;
    }
    GtkTextIter end(int row) {
        auto it = start(row);
        if (!gtk_text_iter_ends_line(&it))
            gtk_text_iter_forward_to_line_end(&it);
        return it;
    }
    int index(int offset) {
        return int(std::upper_bound(data.offsets.begin(), data.offsets.end(), offset) -
                   data.offsets.begin()) -
               1;
    }
    string slice(const GtkTextIter &a, const GtkTextIter &b) {
        auto *raw = gtk_text_buffer_get_text(buffer, &a, &b, true);
        string text(raw);
        g_free(raw);
        return text;
    }
    void reveal(GtkTextIter a, GtkTextIter b) {
        gtk_text_buffer_select_range(buffer, &a, &b);
        gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(view), gtk_text_buffer_get_insert(buffer), 0.1, true, 0,
                                     0.3);
    }
    void copy(bool location) {
        int first = line, through = last, col = column;
        GtkTextIter a, b;
        if (gtk_text_buffer_get_selection_bounds(buffer, &a, &b)) {
            first = gtk_text_iter_get_line(&a) + 1;
            through = gtk_text_iter_get_line(&b) + 1 - gtk_text_iter_starts_line(&b);
            if (first != line || through != last)
                col = 0;
        }
        if (!first)
            return;
        if (!location)
            return clip(slice(start(first), end(through)));
        string value = path + ":" + to_string(first);
        if (through > first)
            value += "-" + to_string(through);
        else if (col)
            value += ":" + to_string(col);
        clip(value);
    }
    void jump(const string &position) {
        int first = 0, through = 0, col = 0;
        auto parse = [](std::string_view s) {
            int x = 0;
            auto [p, ec] = std::from_chars(s.begin(), s.end(), x);
            return ec == std::errc() && p == s.end() && x > 0 ? x : -1;
        };
        auto sep = std::min(position.find_first_of("-:"), position.find("："));
        through = first = parse(position.substr(0, sep));
        if (sep != string::npos) {
            if (position[sep] == '-')
                through = parse(position.substr(sep + 1));
            else
                col = parse(position.substr(sep + (position[sep] == ':' ? 1 : 3)));
        }
        int count = gtk_text_buffer_get_line_count(buffer);
        if (!data.offsets.empty() && first > 0 && through >= first && through <= count && col >= 0) {
            auto a = start(first), b = end(through);
            int i = index(gtk_text_iter_get_offset(&a));
            if (!col || col <= index(gtk_text_iter_get_offset(&b)) - i) {
                if (col) {
                    a = at(data.offsets[i + col - 1]);
                    b = at(data.offsets[i + col]);
                }
                line = first;
                last = through;
                column = col;
                reveal(a, b);
                status("Line " + position);
                return;
            }
        }
        line = last = column = 0;
        auto a = at(0);
        gtk_text_buffer_place_cursor(buffer, &a);
        status("Invalid position. Try 42, 42:7 or 12-16.");
    }
    void step(int delta, bool edge = false) {
        if (hits.empty())
            return;
        GtkTextIter a, b;
        gtk_text_buffer_get_selection_bounds(buffer, &a, &b);
        auto pos = gtk_text_iter_get_offset(&a);
        int n = 0;
        if (edge)
            n = delta > 0 ? 0 : int(hits.size()) - 1;
        else {
            while (n < int(hits.size()) && hits[n].first < pos)
                ++n;
            if (delta < 0)
                --n;
            else if (delta && n < int(hits.size()) && hits[n].first == pos &&
                     hits[n].second == gtk_text_iter_get_offset(&b))
                ++n;
            n = (n + int(hits.size())) % int(hits.size());
        }
        auto [x, y] = hits[n];
        a = at(x);
        line = last = gtk_text_iter_get_line(&a) + 1;
        auto s = start(line);
        column = index(x) - index(gtk_text_iter_get_offset(&s)) + 1;
        reveal(a, at(y));
        status(to_string(n + 1) + " / " + to_string(hits.size()) + (hits.size() == 4096 ? "+" : "") +
               "   ·   " + to_string(line) + ":" + to_string(column));
    }
    void search() {
        hits.clear();
        auto *q = gtk_editable_get_text(GTK_EDITABLE(find));
        if (!*q)
            return status("");
        auto flags = gtk_check_button_get_active(GTK_CHECK_BUTTON(match_case))
                         ? GTK_TEXT_SEARCH_TEXT_ONLY
                         : GTK_TEXT_SEARCH_CASE_INSENSITIVE;
        bool exact = gtk_check_button_get_active(GTK_CHECK_BUTTON(word));
        GtkTextIter from = at(0), a, b;
        while (hits.size() < 4096 && gtk_text_iter_forward_search(&from, q, flags, &a, &b, nullptr)) {
            if (!exact || (gtk_text_iter_starts_word(&a) && gtk_text_iter_ends_word(&b)))
                hits.emplace_back(gtk_text_iter_get_offset(&a), gtk_text_iter_get_offset(&b));
            from = b;
        }
        if (hits.empty())
            status("No matches");
        else
            step(0);
    }
    void show_find() {
        gtk_widget_set_visible(bar, true);
        GtkTextIter a, b;
        if (gtk_text_buffer_get_selection_bounds(buffer, &a, &b)) {
            if (gtk_text_iter_get_line(&a) == gtk_text_iter_get_line(&b) &&
                gtk_text_iter_get_offset(&b) - gtk_text_iter_get_offset(&a) <= 256)
                gtk_editable_set_text(GTK_EDITABLE(find), slice(a, b).c_str());
            else {
                gtk_editable_set_text(GTK_EDITABLE(find), "");
                status("Select at most 256 characters on one line.");
            }
        }
        gtk_widget_grab_focus(find);
    }
    void scale(double level) {
        if (!data.image)
            return;
        zoom = level == 0 ? 0 : std::clamp(level, 0.25, 4.);
        auto w = gdk_pixbuf_get_width(data.image.get()), h = gdk_pixbuf_get_height(data.image.get());
        gtk_widget_set_size_request(picture, zoom ? int(w * zoom) : -1, zoom ? int(h * zoom) : -1);
        gtk_widget_set_halign(picture, zoom ? GTK_ALIGN_CENTER : GTK_ALIGN_FILL);
        gtk_widget_set_valign(picture, zoom ? GTK_ALIGN_CENTER : GTK_ALIGN_FILL);
        status(to_string(w) + " × " + to_string(h) + "   ·   " +
               (zoom ? to_string(int(zoom * 100)) + "%" : "Fit"));
    }
    void load() {
        static std::atomic_flag busy{};
        if (busy.test_and_set())
            return status("Another file is loading. Retry shortly.");
        approved = true;
        status("Loading…");
        gtk_widget_set_sensitive(read, false);
        background<Source>(
            window,
            [name = path] {
                auto result = read_source(name);
                busy.clear();
                return result;
            },
            [this](Source file) {
                gtk_widget_set_sensitive(read, true);
                gtk_button_set_label(GTK_BUTTON(read), "Reload");
                if (!file.error.empty())
                    return status(file.error);
                data = std::move(file);
                bool image = bool(data.image);
                gtk_widget_set_visible(tools, !image);
                gtk_widget_set_visible(zoom_bar, image);
                if (image) {
                    auto *texture = gdk_texture_new_for_pixbuf(data.image.get());
                    gtk_picture_set_paintable(GTK_PICTURE(picture), GDK_PAINTABLE(texture));
                    g_object_unref(texture);
                    scale(0);
                } else {
                    gtk_text_buffer_set_text(buffer, data.text.c_str(), -1);
                    jump(to_string(line) + (last > line ? "-" + to_string(last)
                                            : column    ? ":" + to_string(column)
                                                        : ""));
                    if (gtk_widget_get_visible(bar))
                        search();
                }
            });
    }
    bool key(guint key, GdkModifierType mod) {
        bool ctrl = mod & GDK_CONTROL_MASK, alt = mod & GDK_ALT_MASK, shift = mod & GDK_SHIFT_MASK;
        key = gdk_keyval_to_lower(key);
        if (key == GDK_KEY_Escape) {
            if (gtk_widget_get_visible(bar)) {
                gtk_widget_set_visible(bar, false);
                gtk_widget_grab_focus(view);
            } else
                gtk_window_close(GTK_WINDOW(window));
        } else if (ctrl && key == GDK_KEY_r && approved) {
            if (gtk_widget_get_sensitive(read))
                load();
        } else if (data.image) {
            if (key == GDK_KEY_0)
                scale(0);
            else if (key == GDK_KEY_plus || key == GDK_KEY_equal)
                scale(zoom ? zoom * 1.25 : 1);
            else if (key == GDK_KEY_minus)
                scale(zoom ? zoom / 1.25 : .8);
            else
                return false;
        } else if (data.offsets.empty())
            return false;
        else if (ctrl && key == GDK_KEY_f)
            show_find();
        else if (ctrl && key == GDK_KEY_g)
            gtk_widget_grab_focus(go);
        else if (alt && key == GDK_KEY_c)
            copy(true);
        else if (alt && key == GDK_KEY_l)
            copy(false);
        else if (gtk_widget_get_visible(bar)) {
            if (key == GDK_KEY_F3 || (shift && key == GDK_KEY_Return))
                step(shift ? -1 : 1);
            else if (ctrl && key == GDK_KEY_Home)
                step(1, true);
            else if (ctrl && key == GDK_KEY_End)
                step(-1, true);
            else if (alt && (key == GDK_KEY_a || key == GDK_KEY_w)) {
                auto *b = GTK_CHECK_BUTTON(key == GDK_KEY_a ? match_case : word);
                gtk_check_button_set_active(b, !gtk_check_button_get_active(b));
            } else
                return false;
        } else
            return false;
        return true;
    }
    void build(GtkWindow *parent, bool confirm) {
        window = gtk_window_new();
        g_object_set_data_full(G_OBJECT(window), "preview", this,
                               [](gpointer p) { delete static_cast<Preview *>(p); });
        gtk_window_set_transient_for(GTK_WINDOW(window), parent);
        gtk_window_set_destroy_with_parent(GTK_WINDOW(window), true);
        gtk_window_set_default_size(GTK_WINDOW(window), 800, 540);
        gtk_window_set_title(GTK_WINDOW(window), "Local source preview");
        auto *root = box(true);
        gtk_window_set_child(GTK_WINDOW(window), root);
        gtk_widget_set_margin_start(root, 12);
        gtk_widget_set_margin_end(root, 12);
        gtk_widget_set_margin_top(root, 12);
        gtk_widget_set_margin_bottom(root, 12);
        auto *row = add(root, box());
        auto *label = add(row, gtk_label_new(path.c_str()), true);
        gtk_label_set_xalign(GTK_LABEL(label), 0);
        gtk_label_set_selectable(GTK_LABEL(label), true);
        gtk_label_set_wrap(GTK_LABEL(label), true);
        gtk_label_set_wrap_mode(GTK_LABEL(label), PANGO_WRAP_CHAR);
        button(row, "Copy path", [this] { clip(path); });
        read = button(row, "Read local file", [this] { load(); });
        tools = add(root, box());
        gtk_widget_set_visible(tools, false);
        go = entry(tools, "Line, line:column or range");
        button(tools, "Go", [this] { jump(gtk_editable_get_text(GTK_EDITABLE(go))); });
        button(tools, "Find", [this] { show_find(); });
        button(tools, "Copy location", [this] { copy(true); });
        button(tools, "Copy lines", [this] { copy(false); });
        button(tools, "Copy text", [this] { clip(data.text); });
        g_signal_connect(go, "activate", G_CALLBACK(+[](GtkEntry *e, Preview *s) {
                             s->jump(gtk_editable_get_text(GTK_EDITABLE(e)));
                         }),
                         this);
        bar = add(root, box());
        gtk_widget_set_visible(bar, false);
        find = entry(bar, "Find text");
        gtk_entry_set_max_length(GTK_ENTRY(find), 256);
        match_case = add(bar, gtk_check_button_new_with_label("Match case"));
        gtk_check_button_set_active(GTK_CHECK_BUTTON(match_case), true);
        word = add(bar, gtk_check_button_new_with_label("Whole words"));
        for (auto *control : {match_case, word, find})
            g_signal_connect(control, control == find ? "changed" : "toggled",
                             G_CALLBACK(+[](GtkWidget *, Preview *s) { s->search(); }), this);
        g_signal_connect(find, "activate", G_CALLBACK(+[](GtkEntry *, Preview *s) { s->step(1); }), this);
        button(bar, "Prev", [this] { step(-1); });
        button(bar, "Next", [this] { step(1); });
        zoom_bar = add(root, box());
        gtk_widget_set_visible(zoom_bar, false);
        button(zoom_bar, "Fit", [this] { scale(0); });
        for (int percent : {25, 50, 100, 200, 400})
            button(zoom_bar, (to_string(percent) + "%").c_str(), [this, percent] { scale(percent * .01); });
        message = add(root, gtk_label_new("Check the local path above before reading this file."));
        scroll = add(root, gtk_scrolled_window_new());
        gtk_widget_set_vexpand(scroll, true);
        picture = gtk_picture_new();
        view = gtk_text_view_new();
        buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
        gtk_text_view_set_editable(GTK_TEXT_VIEW(view), false);
        gtk_text_view_set_monospace(GTK_TEXT_VIEW(view), true);
        gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_WORD_CHAR);
        auto *stack = gtk_stack_new();
        gtk_stack_add_child(GTK_STACK(stack), view);
        gtk_stack_add_child(GTK_STACK(stack), picture);
        gtk_stack_set_hhomogeneous(GTK_STACK(stack), false);
        gtk_stack_set_vhomogeneous(GTK_STACK(stack), false);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), stack);
        g_signal_connect(picture, "notify::paintable", G_CALLBACK(+[](GtkWidget *w, GParamSpec *, gpointer) {
                             gtk_stack_set_visible_child(GTK_STACK(gtk_widget_get_parent(w)), w);
                         }),
                         nullptr);
        auto *click = gtk_gesture_click_new();
        g_signal_connect(
            click, "released", G_CALLBACK(+[](GtkGestureClick *, int n, double, double, Preview *s) {
                if (n != 1 || s->data.offsets.empty() || gtk_text_buffer_get_has_selection(s->buffer))
                    return;
                GtkTextIter it;
                gtk_text_buffer_get_iter_at_mark(s->buffer, &it, gtk_text_buffer_get_insert(s->buffer));
                s->jump(to_string(gtk_text_iter_get_line(&it) + 1));
            }),
            this);
        gtk_widget_add_controller(view, GTK_EVENT_CONTROLLER(click));
        auto *keys = gtk_event_controller_key_new();
        gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
        g_signal_connect(keys, "key-pressed",
                         G_CALLBACK(+[](GtkEventControllerKey *, guint k, guint, GdkModifierType m,
                                        Preview *s) -> gboolean { return s->key(k, m); }),
                         this);
        gtk_widget_add_controller(window, keys);
        auto *drag = gtk_gesture_drag_new();
        g_signal_connect(drag, "drag-begin", G_CALLBACK(+[](GtkGestureDrag *, double, double, Preview *s) {
                             s->drag_x = gtk_adjustment_get_value(
                                 gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(s->scroll)));
                             s->drag_y = gtk_adjustment_get_value(
                                 gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(s->scroll)));
                         }),
                         this);
        g_signal_connect(
            drag, "drag-update", G_CALLBACK(+[](GtkGestureDrag *, double x, double y, Preview *s) {
                gtk_adjustment_set_value(gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(s->scroll)),
                                         s->drag_x - x);
                gtk_adjustment_set_value(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(s->scroll)),
                                         s->drag_y - y);
            }),
            this);
        gtk_widget_add_controller(picture, GTK_EVENT_CONTROLLER(drag));
        auto *wheel = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_VERTICAL);
        gtk_event_controller_set_propagation_phase(wheel, GTK_PHASE_CAPTURE);
        g_signal_connect(
            wheel, "scroll",
            G_CALLBACK(+[](GtkEventControllerScroll *c, double, double y, Preview *s) -> gboolean {
                if (!(gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(c)) &
                      GDK_CONTROL_MASK) ||
                    !s->data.image)
                    return false;
                s->key(y < 0 ? GDK_KEY_plus : GDK_KEY_minus, GDK_CONTROL_MASK);
                return true;
            }),
            this);
        gtk_widget_add_controller(scroll, wheel);
        gtk_window_present(GTK_WINDOW(window));
        if (!confirm)
            load();
    }
};

struct Tree {
    struct Item {
        string path;
        bool dir;
    };
    using Listing = std::vector<Item>;
    GtkWidget *panel{}, *rows{}, *filter{}, *hidden{}, *status{};
    std::function<void(string)> open;
    std::function<bool(string)> open_notebook;
    string root;
    std::map<string, Listing> loaded;
    std::set<string> expanded;
    unsigned generation = 0;

    void fetch(const string &path) {
        expanded.insert(path);
        gtk_label_set_text(GTK_LABEL(status), "Loading…");
        background<Listing>(
            panel,
            [path] {
                Listing items;
                std::error_code ec;
                fs::directory_iterator iter(path, ec);
                for (; !ec && iter != fs::directory_iterator{} && items.size() < 1024; iter.increment(ec)) {
                    auto p = iter->path().string();
                    auto type = iter->symlink_status(ec);
                    if (valid_path(p) && (fs::is_directory(type) || fs::is_regular_file(type)))
                        items.push_back({p, fs::is_directory(type)});
                }
                std::sort(items.begin(), items.end(),
                          [](auto &a, auto &b) { return a.dir != b.dir ? a.dir : a.path < b.path; });
                return items;
            },
            [this, path, epoch = generation](Listing items) {
                if (epoch != generation)
                    return;
                gtk_label_set_text(GTK_LABEL(status), items.empty()          ? "Empty or unavailable"
                                                      : items.size() == 1024 ? "Showing first 1024 entries"
                                                                             : "");
                loaded[path] = std::move(items);
                render();
            });
    }
    void render() {
        while (auto *child = gtk_widget_get_first_child(rows))
            gtk_box_remove(GTK_BOX(rows), child);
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
        std::vector<std::pair<Item, int>> visible;
        auto visit = [&](auto &&self, const string &dir, int depth) -> void {
            if (!loaded.contains(dir) || depth > 64)
                return;
            for (auto &item : loaded.at(dir)) {
                string name = fs::path(item.path).filename();
                if (!show && name.starts_with('.'))
                    continue;
                size_t before = visible.size();
                visible.emplace_back(item, depth);
                if (item.dir && (expanded.contains(item.path) || !query.empty()))
                    self(self, item.path, depth + 1);
                auto target = paths ? fs::path(item.path).lexically_relative(root).string() : name;
                if (before + 1 == visible.size() && fold(target).find(query) == string::npos)
                    visible.pop_back();
            }
        };
        visit(visit, root, 0);
        for (auto &[item, depth] : visible) {
            auto *row = add(rows, box());
            gtk_widget_set_margin_start(row, std::min(70, depth * 12));
            auto name = fs::path(item.path).filename().string();
            if (item.dir)
                name = (expanded.contains(item.path) ? "▾  " : "▸  ") + name;
            auto *b = button(row, name.c_str(), [this, it = item] {
                if (!it.dir) {
                    if (open_notebook && is_notebook_path(it.path)) {
                        auto launch = open_notebook;
                        if (launch(it.path))
                            return;
                    }
                    auto *preview = new Preview;
                    preview->path = it.path;
                    preview->build(GTK_WINDOW(gtk_widget_get_root(panel)), false);
                } else if (!loaded.contains(it.path))
                    fetch(it.path);
                else {
                    if (!expanded.erase(it.path))
                        expanded.insert(it.path);
                    render();
                }
            });
            gtk_widget_set_hexpand(b, true);
            gtk_widget_add_css_class(b, "flat");
            gtk_widget_set_tooltip_text(b, item.path.c_str());
            auto *label = GTK_LABEL(gtk_button_get_child(GTK_BUTTON(b)));
            gtk_label_set_xalign(label, 0);
            gtk_label_set_ellipsize(label, PANGO_ELLIPSIZE_MIDDLE);
            if (item.dir && open) {
                auto *launch = button(row, "↗", [this, p = item.path] {
                    auto fn = open;
                    fn(p);
                });
                gtk_widget_add_css_class(launch, "flat");
                gtk_widget_set_tooltip_text(launch, "New shell here");
            }
        }
    }
};
} // namespace

GtkWidget *files_panel(const string &root, std::function<void(string)> open_directory,
                       std::function<bool(string)> open_notebook) {
    auto *t = new Tree;
    t->root = root;
    t->open = std::move(open_directory);
    t->open_notebook = std::move(open_notebook);
    t->panel = box(true);
    g_object_set_data_full(G_OBJECT(t->panel), "tree", t, [](gpointer p) { delete static_cast<Tree *>(p); });
    if (!valid_path(root)) {
        add(t->panel, gtk_label_new("A local directory is required."));
        return t->panel;
    }
    auto *location = add(t->panel, gtk_label_new(root.c_str()));
    gtk_label_set_ellipsize(GTK_LABEL(location), PANGO_ELLIPSIZE_MIDDLE);
    gtk_widget_set_tooltip_text(location, root.c_str());
    t->filter = entry(t->panel, "Filter files or path:…");
    auto *row = add(t->panel, box());
    t->hidden = add(row, gtk_check_button_new_with_label("Hidden"));
    button(row, "Refresh", [t] {
        ++t->generation;
        t->loaded.clear();
        t->expanded.clear();
        t->fetch(t->root);
    });
    t->status = add(t->panel, gtk_label_new(""));
    auto *scroll = add(t->panel, gtk_scrolled_window_new());
    gtk_widget_set_vexpand(scroll, true);
    t->rows = box(true);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), t->rows);
    g_signal_connect(t->hidden, "toggled", G_CALLBACK(+[](GtkWidget *, Tree *s) { s->render(); }), t);
    g_signal_connect(t->filter, "changed", G_CALLBACK(+[](GtkWidget *, Tree *s) { s->render(); }), t);
    t->fetch(root);
    return t->panel;
}

void preview_file(GtkWindow *parent, const string &path, int line, int column) {
    if (!valid_path(path))
        return;
    auto *p = new Preview;
    p->path = path;
    p->line = p->last = line;
    // A tool may report bytes instead of Unicode columns. Display this only as a hint.
    p->build(parent, true);
    if (column > 0)
        p->status("Reported column " + to_string(column) + ". Check local path before reading.");
}
} // namespace temper
