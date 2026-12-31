#include "files.hpp"
#include "excerpt_ui.hpp"
#include "file_access.hpp"
#include "markdown_view.hpp"
#include "preview_document.hpp"
#include "preview_image.hpp"
#include "preview_outline.hpp"
#include "preview_position.hpp"
#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <gtksourceview/gtksource.h>
#include <memory>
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
using namespace local;

struct Source {
    string text, error, source;
    // Buffer offset of every original scalar, plus a sentinel.
    std::vector<int> offsets;
    std::shared_ptr<GdkPixbuf> image;
    Outline outline;
    markdown::Blocks blocks;
    bool highlight{};
    string type;
    unsigned page = 1, pages = 1;
    bool truncated{};
    bool literal_name{};
    int table_rule_line = 0;
    bool converted() const { return !type.empty(); }
};
enum class Format { Source, Table, Json, Records, Pdf, Workbook, Publication };
Format format_for(const string &path, bool exact_source) {
    string ext = fold(fs::path(path).extension().string());
    bool table = ext == ".csv" || ext == ".tsv" || ext == ".tab" || ext == ".psv";
    bool json = ext == ".json" || ext == ".geojson" || ext == ".ipynb";
    bool records = ext == ".log" || ext == ".srt" || ext == ".vtt" || ext == ".lrc" || ext == ".jsonl" ||
                   ext == ".ndjson";
    bool pdf = ext == ".pdf";
    // Never fall back to notebook outputs, even for a reported source position.
    if (pdf)
        return Format::Pdf;
    if (!ext.empty()) {
        auto kind = document::office_kind(std::string_view(ext).substr(1));
        if (kind != document::OfficeKind::None)
            return kind == document::OfficeKind::Workbook ? Format::Workbook : Format::Publication;
    }
    if (exact_source && ext != ".ipynb")
        return Format::Source;
    return table ? Format::Table : json ? Format::Json : records ? Format::Records : Format::Source;
}
Source read_source(const string &path, const ProjectRoot *project, unsigned page, Format format) {
    Source result;
    auto fail = [&](const char *error) {
        result.error = error;
        return std::move(result);
    };
    string ext = fold(fs::path(path).extension().string());
    bool raster = ext == ".png" || ext == ".jpg" || ext == ".jpeg";
    bool pdf = format == Format::Pdf;
    bool office = format == Format::Workbook || format == Format::Publication;
    bool table = format == Format::Table, records = format == Format::Records;
    bool converted = format != Format::Source;
    if (raster || converted) {
        Fd ref{project ? project->pin(path) : lookup(path)};
        struct stat st{};
        if (fstat(ref.fd, &st) || !S_ISREG(st.st_mode))
            return fail("Choose a local regular file without symlinks.");
        size_t limit = (pdf || office ? 64u : (table || records ? 16u : 4u)) * 1024 * 1024;
        if (st.st_size < 0 || st.st_size > static_cast<off_t>(limit))
            return fail(pdf                  ? "PDF preview limit is 64 MiB."
                        : office             ? "Office and EPUB preview limit is 64 MiB."
                        : (table || records) ? "Record preview limit is 16 MiB."
                        : raster             ? "Image preview limit is 4 MiB."
                                             : "Document preview limit is 4 MiB.");
        Fd file{open(("/proc/self/fd/" + to_string(ref.fd)).c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK)};
        string input(st.st_size + 1, 0);
        size_t size = 0;
        while (size < input.size()) {
            auto n = read(file.fd, input.data() + size, input.size() - size);
            if (n < 0)
                return fail("File could not be read.");
            if (n == 0)
                break;
            size += n;
        }
        auto unchanged = [&] {
            Fd current{project ? project->pin(path) : lookup(path)};
            struct stat after{};
            return !fstat(current.fd, &after) && after.st_dev == st.st_dev && after.st_ino == st.st_ino &&
                   after.st_size == st.st_size && after.st_mtim.tv_sec == st.st_mtim.tv_sec &&
                   after.st_mtim.tv_nsec == st.st_mtim.tv_nsec;
        };
        if (size != size_t(st.st_size) || !unchanged())
            return fail("The file changed. Reload it and try again.");
        input.resize(size);
        if (converted) {
            try {
                auto kind = std::string_view(ext).substr(1);
                auto doc = pdf      ? document::pdf(input, page)
                           : office ? document::office(kind, input, page)
                           : table  ? document::table(kind, input, page)
                                    : document::records(kind, input, page);
                if (!unchanged())
                    return fail("The file changed during conversion. Try again.");
                result.type = std::move(doc.label);
                result.page = doc.number;
                result.pages = doc.pages;
                result.truncated = doc.truncated;
                result.table_rule_line = doc.table_rule_line;
                result.image = std::move(doc.image);
                if (result.image)
                    return result;
                result.source = std::move(doc.text);
            } catch (const std::exception &e) {
                return fail(e.what());
            }
        } else {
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
            bool ok = gdk_pixbuf_loader_write(loader, reinterpret_cast<const guchar *>(input.data()), size,
                                              nullptr);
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
    } else
        try {
            result.source = excerpt::read(path, project);
        } catch (const std::exception &e) {
            return fail(e.what());
        }
    int offset = 0;
    for (auto p = result.source.c_str(); *p; p = g_utf8_next_char(p)) {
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
    if (!converted) {
        result.outline = preview_outline(path, result.source);
        if (markdown::supported(path) && !result.source.empty())
            result.blocks = markdown::parse(result.source);
    }
    result.highlight = preview_can_highlight(result.text);
    return result;
}

Source read_ambiguous(const string &literal, const string &fallback, Format format) {
    // Only a missing leaf allows the fallback. In particular a directory,
    // symlink, unreadable or oversized literal file must not redirect a read.
    fs::path name(literal);
    Fd dir{lookup(name.parent_path())};
    struct stat st{};
    if (dir.fd >= 0) {
        if (fstatat(dir.fd, name.filename().c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0) {
            auto result = read_source(literal, nullptr, 1, Format::Source);
            result.literal_name = true;
            return result;
        }
        if (errno == ENOENT)
            return read_source(fallback, nullptr, 1, format);
    }
    Source result;
    result.error = "Cannot check the literal file. No fallback was opened.";
    return result;
}

struct Preview {
    GtkWidget *window{}, *go{}, *bar{}, *find{}, *match_case{}, *word{}, *message{}, *view{}, *read{},
        *tools{}, *outline{}, *outline_panel{}, *text_scroll{}, *rendered{}, *render_scroll{}, *copy_text{},
        *wrap{}, *notice{}, *details{}, *matches{}, *prev{}, *next{};
    GtkTextBuffer *buffer{};
    string path, reported, literal;
    GtkWidget *path_label{};
    std::shared_ptr<const ProjectRoot> project;
    GtkWidget *pager{}, *page_number{}, *page_count{}, *back{}, *forward{}, *where{};
    bool approved = false, exact_source = false;
    Format format = Format::Source;
    unsigned requested = 1;
    bool submit_after_load = false;
    int line = 1, last = 1, column = 0;
    Source data;
    PreviewImage image_view;
    PreviewPosition reader;
    std::vector<std::pair<int, int>> hits;
    GtkTextTag *match{}, *current{};
    size_t active = string::npos;
    guint scroll_tick{};
    int scroll_frame{}, scroll_offset{};
    std::pair<int, int> prior_selection{};

    void describe() {
        auto *language = gtk_source_buffer_get_language(GTK_SOURCE_BUFFER(buffer));
        string label = data.converted() ? data.type
                       : language       ? gtk_source_language_get_name(language)
                                        : "Text";
        size_t bytes = data.text.size();
        char size[32];
        if (bytes < 1024)
            g_snprintf(size, sizeof size, "%zu B", bytes);
        else if (bytes < 1024 * 1024)
            g_snprintf(size, sizeof size, "%.1f KiB", bytes / 1024.);
        else
            g_snprintf(size, sizeof size, "%.2f MiB", bytes / (1024. * 1024.));
        int lines = gtk_text_buffer_get_line_count(buffer);
        label += "   ·   " + string(size) + "   ·   " +
                 (data.text.empty() ? "Empty file" : to_string(lines) + (lines == 1 ? " line" : " lines"));
        if (data.truncated)
            label += "   ·   Truncated";
        gtk_label_set_text(GTK_LABEL(details), label.c_str());
    }
    void location() {
        auto value = line && !data.text.empty() ? position() : string();
        gtk_editable_set_text(GTK_EDITABLE(go), value.c_str());
        status(line && !data.text.empty() ? (data.converted() ? "Page line " : "Line ") + value : "");
    }
    void status(const string &s) { gtk_label_set_text(GTK_LABEL(message), s.c_str()); }
    void clip(const string &s) {
        gdk_clipboard_set_text(gtk_widget_get_clipboard(window), s.c_str());
        if (literal.empty())
            status("Copied"); // Keep both proposed paths visible until approval.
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
    void reveal_cursor() {
        reader.cancel(GTK_TEXT_VIEW(view));
        GtkTextIter it;
        auto *mark = gtk_text_buffer_get_insert(buffer);
        gtk_text_buffer_get_iter_at_mark(buffer, &it, mark);
        scroll_offset = gtk_text_iter_get_offset(&it);
        gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(view), mark, 0.1, true, 0, 0.3);
        // GTK can clamp a horizontal jump to the previous line width before
        // a reload, gutter resize or wrap change has reached layout.
        scroll_frame = 0;
        if (!scroll_tick)
            scroll_tick = gtk_widget_add_tick_callback(
                view,
                [](GtkWidget *w, GdkFrameClock *, gpointer data) -> gboolean {
                    auto *self = static_cast<Preview *>(data);
                    if (++self->scroll_frame < 3)
                        return G_SOURCE_CONTINUE;
                    self->scroll_tick = 0;
                    auto *mark = gtk_text_buffer_get_insert(self->buffer);
                    GtkTextIter at;
                    gtk_text_buffer_get_iter_at_mark(self->buffer, &at, mark);
                    if (self->scroll_offset == gtk_text_iter_get_offset(&at)) {
                        GdkRectangle cell, viewport;
                        auto *text = GTK_TEXT_VIEW(w);
                        gtk_text_view_get_iter_location(text, &at, &cell);
                        gtk_text_view_get_visible_rect(text, &viewport);
                        if (!gdk_rectangle_intersect(&cell, &viewport, nullptr))
                            gtk_text_view_scroll_to_mark(text, mark, 0.1, true, 0, 0.3);
                    }
                    return G_SOURCE_REMOVE;
                },
                this, nullptr);
    }
    void reveal(GtkTextIter a, GtkTextIter b) {
        gtk_text_buffer_select_range(buffer, &a, &b);
        reveal_cursor();
    }
    std::pair<int, int> range() const {
        int first = line, through = last;
        GtkTextIter a, b;
        if (gtk_text_buffer_get_selection_bounds(buffer, &a, &b)) {
            first = gtk_text_iter_get_line(&a) + 1;
            through = gtk_text_iter_get_line(&b) + 1 - gtk_text_iter_starts_line(&b);
        }
        return {first, through};
    }
    excerpt::Segment selection() const {
        if (!gtk_widget_get_sensitive(read))
            throw std::runtime_error("Wait for the current file to load.");
        auto [first, through] = range();
        if (!gtk_text_buffer_get_has_selection(buffer)) {
            GtkTextIter cursor;
            gtk_text_buffer_get_iter_at_mark(buffer, &cursor, gtk_text_buffer_get_insert(buffer));
            if (gtk_text_iter_is_end(&cursor) && gtk_text_iter_starts_line(&cursor))
                return {path, 0, 0, {}};
            first = through = gtk_text_iter_get_line(&cursor) + 1;
        }
        if (!first || data.source.empty())
            return {path, 0, 0, {}};
        return excerpt::select(path, data.source, first, through);
    }
    void copy(bool location) {
        if (!gtk_widget_get_sensitive(read))
            return status("Wait for the current page to load.");
        if (location && data.converted())
            return status("Converted text has no source location.");
        auto [first, through] = range();
        int col = first == line && through == last ? column : 0;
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
    string position() const {
        return to_string(line) + (last > line ? "-" + to_string(last)
                                  : column    ? ":" + to_string(column)
                                              : "");
    }
    void jump(const string &position, bool scroll = true) {
        clear_current();
        if (!hits.empty())
            match_count(to_string(hits.size()) + (hits.size() == 4096 ? "+ matches"
                                                  : hits.size() == 1  ? " match"
                                                                      : " matches"));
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
                if (scroll)
                    reveal(a, b);
                else
                    gtk_text_buffer_select_range(buffer, &a, &b);
                location();
                return;
            }
        }
        line = last = column = 0;
        auto a = at(0);
        gtk_text_buffer_place_cursor(buffer, &a);
        status("Invalid position. Choose a line from 1 to " + to_string(count) +
               ", a line:column or a range.");
    }
    void clear_current() {
        if (active == string::npos)
            return;
        auto a = at(hits[active].first), b = at(hits[active].second);
        gtk_text_buffer_remove_tag(buffer, current, &a, &b);
        active = string::npos;
    }
    void match_count(const string &text) {
        gtk_label_set_text(GTK_LABEL(matches), text.c_str());
        gtk_widget_set_visible(matches, !text.empty());
        gtk_widget_set_sensitive(prev, !hits.empty());
        gtk_widget_set_sensitive(next, !hits.empty());
    }
    void clear_hits() {
        clear_current();
        if (!hits.empty()) {
            auto a = at(hits.front().first), b = at(hits.back().second);
            gtk_text_buffer_remove_tag(buffer, match, &a, &b);
            hits.clear();
        }
        match_count("");
    }
    void highlight() {
        // Keep both search styles above syntax colors. Adjacent hits can
        // share one background while remaining distinct stops for F3.
        int top = gtk_text_tag_table_get_size(gtk_text_buffer_get_tag_table(buffer)) - 1;
        if (gtk_text_tag_get_priority(current) != top)
            gtk_text_tag_set_priority(current, top);
        if (gtk_text_tag_get_priority(match) != top - 1)
            gtk_text_tag_set_priority(match, top - 1);
        for (size_t i = 0; i < hits.size();) {
            auto [first, last] = hits[i++];
            while (i < hits.size() && hits[i].first == last)
                last = hits[i++].second;
            auto a = at(first), b = at(last);
            gtk_text_buffer_apply_tag(buffer, match, &a, &b);
        }
    }
    void step(int delta, bool edge = false, bool scroll = true) {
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
        clear_current();
        active = n;
        a = at(x);
        b = at(y);
        gtk_text_buffer_apply_tag(buffer, current, &a, &b);
        line = last = gtk_text_iter_get_line(&a) + 1;
        auto s = start(line);
        column = index(x) - index(gtk_text_iter_get_offset(&s)) + 1;
        if (scroll)
            reveal(a, b);
        else
            gtk_text_buffer_select_range(buffer, &a, &b);
        location();
        match_count(to_string(n + 1) + " / " + to_string(hits.size()) + (hits.size() == 4096 ? "+" : ""));
    }
    void search(bool scroll = true) {
        clear_hits();
        auto *q = gtk_editable_get_text(GTK_EDITABLE(find));
        if (!*q)
            return status("");
        // A 257th character signals overflow rather than searching a
        // silently shortened prefix from a long paste.
        if (g_utf8_strlen(q, -1) > 256 || std::strpbrk(q, "\r\n"))
            return status("Search one line of at most 256 characters.");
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
        if (hits.empty()) {
            match_count("No matches");
            status("");
        } else {
            highlight();
            step(0, false, scroll);
        }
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
        if (hits.empty() && *gtk_editable_get_text(GTK_EDITABLE(find)))
            search();
        gtk_widget_grab_focus(find);
        gtk_editable_select_region(GTK_EDITABLE(find), 0, -1);
    }
    void wrap_lines(bool enabled) {
        auto *text = GTK_TEXT_VIEW(view);
        reader.cancel(text);
        // Follow a visible search result through reflow. Leave the reading
        // position alone if the user has already scrolled away from it.
        bool keep = false;
        auto *mark = gtk_text_buffer_get_insert(buffer);
        if (active != string::npos) {
            GtkTextIter hit;
            gtk_text_buffer_get_iter_at_mark(buffer, &hit, mark);
            GdkRectangle cell, viewport;
            gtk_text_view_get_iter_location(text, &hit, &cell);
            gtk_text_view_get_visible_rect(text, &viewport);
            keep = gtk_text_iter_get_offset(&hit) == hits[active].first &&
                   gdk_rectangle_intersect(&cell, &viewport, nullptr);
        }
        gtk_text_view_set_wrap_mode(text, enabled ? GTK_WRAP_WORD_CHAR : GTK_WRAP_NONE);
        gtk_source_view_set_show_line_numbers(GTK_SOURCE_VIEW(view), !enabled);
        if (keep)
            reveal_cursor();
    }
    void source_mode() { gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(rendered), false); }
    void show_markdown() {
        bool show = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(rendered)) && !data.blocks.empty();
        if (show) {
            clear_hits();
            gtk_widget_set_visible(bar, false);
            auto *pane = GTK_SCROLLED_WINDOW(render_scroll);
            if (!gtk_scrolled_window_get_child(pane))
                gtk_scrolled_window_set_child(pane, markdown::render(data.blocks));
        }
        gtk_widget_set_visible(tools, !show && !data.image);
        gtk_widget_set_visible(text_scroll, !show && !data.image);
        gtk_widget_set_visible(render_scroll, show);
        gtk_widget_set_visible(wrap, !show && !data.text.empty());
        gtk_widget_grab_focus(show ? render_scroll : view);
        if (show)
            status("Rendered Markdown   •   Ctrl+Shift+M to view source");
        else
            location();
    }
    void show_outline(bool show) {
        show = show && !data.outline.items.empty();
        gtk_widget_set_visible(outline_panel, show);
        auto *pane = GTK_SCROLLED_WINDOW(outline_panel);
        gtk_scrolled_window_set_child(pane, nullptr);
        if (!show)
            return;
        auto *list = GTK_LIST_BOX(gtk_list_box_new());
        gtk_list_box_set_activate_on_single_click(list, true);
        for (const auto &item : data.outline.items) {
            auto *row = box();
            gtk_widget_set_margin_start(row, 6 + 10 * std::min(4, item.level - 1));
            gtk_widget_set_margin_end(row, 6);
            gtk_widget_set_margin_top(row, 6);
            gtk_widget_set_margin_bottom(row, 6);
            auto *name = add(row, gtk_label_new(item.label.c_str()), true);
            gtk_label_set_xalign(GTK_LABEL(name), 0);
            gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
            gtk_widget_set_tooltip_text(name, item.label.c_str());
            auto *number = add(row, gtk_label_new(to_string(item.line).c_str()));
            gtk_widget_add_css_class(number, "caption");
            gtk_list_box_append(list, row);
        }
        g_signal_connect_object(
            list, "row-activated", G_CALLBACK(+[](GtkListBox *list, GtkListBoxRow *row, GtkWidget *win) {
                // The old list is detached before a reload can replace the snapshot.
                if (gtk_widget_get_root(GTK_WIDGET(list)) != GTK_ROOT(win))
                    return;
                auto *self = static_cast<Preview *>(g_object_get_data(G_OBJECT(win), "preview"));
                size_t index = gtk_list_box_row_get_index(row);
                if (index >= self->data.outline.items.size())
                    return;
                self->source_mode();
                gtk_widget_grab_focus(self->view);
                self->jump(to_string(self->data.outline.items[index].line));
            }),
            window, G_CONNECT_DEFAULT);
        gtk_scrolled_window_set_child(pane, GTK_WIDGET(list));
        gtk_widget_grab_focus(GTK_WIDGET(gtk_list_box_get_row_at_index(list, 0)));
    }
    void replace_source(bool restore) {
        // Highlight the displayed (escaped) snapshot in place.
        // No loader, extra file read or source transformation.
        auto *source = GTK_SOURCE_BUFFER(buffer);
        // Replace the text and the language in one layout pass.
        // Otherwise the scrollbar can render with stale geometry.
        gtk_widget_set_visible(view, false);
        gtk_source_buffer_set_language(source, nullptr);
        gtk_text_buffer_set_text(buffer, data.text.c_str(), -1);
        if (format == Format::Table || format == Format::Workbook) {
            // The aligned table reserves two character cells for CJK. Avoid
            // mixing Latin monospace with proportional CJK fallback glyphs.
            GtkTextIter begin, end;
            gtk_text_buffer_get_bounds(buffer, &begin, &end);
            gtk_text_buffer_apply_tag_by_name(buffer, "table-font", &begin, &end);
            // Some CJK fonts give box drawing the same advance as Han
            // characters. The horizontal rule needs one Latin cell per
            // dash, while each intersection must align with a vertical bar.
            if (data.table_rule_line && gtk_text_buffer_get_line_count(buffer) >= data.table_rule_line) {
                auto it = start(data.table_rule_line);
                while (!gtk_text_iter_ends_line(&it)) {
                    if (gtk_text_iter_get_char(&it) != 0x2500) {
                        gtk_text_iter_forward_char(&it);
                        continue;
                    }
                    auto first = it;
                    while (gtk_text_iter_get_char(&it) == 0x2500)
                        gtk_text_iter_forward_char(&it);
                    gtk_text_buffer_apply_tag_by_name(buffer, "table-rule", &first, &it);
                }
            }
        }
        if (data.highlight) {
            auto name = string(preview_language_hint(path));
            auto *manager = gtk_source_language_manager_get_default();
            if (!name.empty())
                gtk_source_buffer_set_language(
                    source, gtk_source_language_manager_guess_language(manager, name.c_str(), nullptr));
        }
        gtk_widget_set_visible(view, true);
        if (!editing_page())
            gtk_widget_grab_focus(view);
        if (restore) {
            // A reported location can become valid on a later revision.
            // Revalidate it without scrolling past the reader's viewport.
            if (project && !data.converted())
                jump(line ? position() : reported, false);
            else {
                line = last = column = 0;
                location();
            }
            scroll_offset = -1;
            reader.restore(GTK_TEXT_VIEW(view));
        } else
            jump(line ? position() : project ? reported : "1");
        // Refresh the active hit without overriding the reader's viewport.
        if (gtk_widget_get_visible(bar))
            search(!restore);
    }
    std::pair<int, int> selection_offsets() {
        GtkTextIter cursor, bound;
        gtk_text_buffer_get_iter_at_mark(buffer, &cursor, gtk_text_buffer_get_insert(buffer));
        gtk_text_buffer_get_iter_at_mark(buffer, &bound, gtk_text_buffer_get_selection_bound(buffer));
        return {gtk_text_iter_get_offset(&cursor), gtk_text_iter_get_offset(&bound)};
    }
    void retain_selection() {
        // GTK can release the primary selection while the toolbar changes
        // focus. Restore it only when the same snapshot remains on screen
        // and the user has not made a new selection or moved the cursor.
        auto [cursor, bound] = prior_selection;
        if (cursor != bound && selection_offsets() == std::pair{cursor, cursor}) {
            auto a = at(cursor), b = at(bound);
            gtk_text_buffer_select_range(buffer, &a, &b);
        }
    }
    bool editing_page() const {
        auto *focus = gtk_window_get_focus(GTK_WINDOW(window));
        return gtk_widget_get_visible(pager) && focus &&
               (focus == page_number || gtk_widget_is_ancestor(focus, page_number));
    }
    bool awaiting_page_count() const {
        return format != Format::Source && !data.converted() && !gtk_widget_get_sensitive(read);
    }
    void reset_page_number() {
        auto number = to_string(requested);
        if (number != gtk_editable_get_text(GTK_EDITABLE(page_number)))
            gtk_editable_set_text(GTK_EDITABLE(page_number), number.c_str());
    }
    void refresh_pages(bool keep_draft = false) {
        gtk_widget_set_visible(pager, data.pages > 1);
        gtk_widget_set_sensitive(back, requested > 1);
        gtk_widget_set_sensitive(forward, requested < data.pages);
        // A slow read can finish in the middle of typing the next jump.
        if (!keep_draft || !editing_page())
            reset_page_number();
        gtk_label_set_text(GTK_LABEL(page_count), ("/ " + to_string(data.pages)).c_str());
    }
    void turn(unsigned target) {
        if (!target || target > data.pages)
            return status("Choose a page from 1 to " + to_string(data.pages) + ".");
        if (requested == target && !gtk_widget_get_visible(notice))
            return refresh_pages();
        requested = target;
        refresh_pages();
        if (gtk_widget_get_sensitive(read))
            load();
    }
    void page_input() {
        if (awaiting_page_count()) {
            submit_after_load = editing_page();
            return;
        }
        g_autofree char *raw = g_strdup(gtk_editable_get_text(GTK_EDITABLE(page_number)));
        std::string_view input = g_strstrip(raw);
        unsigned target{};
        auto [end, error] = std::from_chars(input.data(), input.data() + input.size(), target);
        if (error != std::errc{} || end != input.data() + input.size() || !target || target > data.pages) {
            gtk_editable_select_region(GTK_EDITABLE(page_number), 0, -1);
            return turn(0);
        }
        gtk_widget_grab_focus(data.image                       ? image_view.scroll
                              : gtk_widget_get_sensitive(view) ? view
                                                               : text_scroll);
        turn(target);
    }
    void loaded(Source file) {
        const bool submit = std::exchange(submit_after_load, false) && editing_page();
        gtk_widget_set_sensitive(read, true);
        gtk_widget_set_sensitive(tools, true);
        gtk_widget_set_sensitive(view, true);
        gtk_widget_set_sensitive(bar, true);
        bool have_snapshot = data.image || !data.offsets.empty();
        if (!file.error.empty()) {
            requested = data.page;
            refresh_pages(true);
            source_mode();
            gtk_button_set_label(GTK_BUTTON(read), have_snapshot ? "Reload" : "Retry");
            if (have_snapshot)
                file.error += "  Reload failed. Showing the last preview.";
            gtk_label_set_text(GTK_LABEL(notice), file.error.c_str());
            gtk_widget_set_visible(notice, true);
            gtk_widget_set_visible(wrap, !data.text.empty());
            gtk_widget_set_visible(copy_text, !data.offsets.empty());
            retain_selection();
            return status("");
        }
        gtk_widget_set_visible(notice, false);
        gtk_button_set_label(GTK_BUTTON(read), "Reload");
        if (!literal.empty()) {
            // Lock reloads, path copies, excerpt actions and Git review to
            // the name that actually supplied this snapshot.
            if (file.literal_name) {
                path = literal;
                format = Format::Source;
                line = last = 1;
                column = 0;
            }
            literal.clear();
            gtk_label_set_text(GTK_LABEL(path_label), path.c_str());
        }
        bool changed_page = data.page != file.page;
        if (changed_page || (file.converted() && !data.converted())) {
            line = last = 1;
            column = 0;
            reader.cancel(GTK_TEXT_VIEW(view));
        }
        bool same = !changed_page && !data.offsets.empty() && data.source == file.source;
        bool restore = !same && !changed_page && !data.offsets.empty() && gtk_widget_get_visible(text_scroll);
        if (restore)
            reader.capture(GTK_TEXT_VIEW(view));
        if (!same)
            clear_hits();
        data = std::move(file);
        requested = data.page;
        refresh_pages(true);
        gtk_widget_set_visible(where, !data.converted());
        gtk_button_set_label(GTK_BUTTON(copy_text),
                             data.converted() && data.pages > 1 ? "Copy page" : "Copy text");
        gtk_widget_set_tooltip_text(copy_text, data.converted() ? "Copy the displayed page"
                                                                : "Copy the full source text");
        if (data.blocks.empty())
            source_mode();
        bool image = bool(data.image);
        gtk_widget_set_visible(copy_text, !image);
        gtk_widget_set_visible(wrap, !data.text.empty());
        gtk_widget_set_visible(tools, !image);
        gtk_widget_set_visible(image_view.tools, image);
        gtk_widget_set_visible(text_scroll, !image);
        gtk_widget_set_visible(image_view.scroll, image);
        if (image) {
            gtk_label_set_text(GTK_LABEL(details),
                               data.converted()
                                   ? data.type.c_str()
                                   : fold(fs::path(path).extension().string()).substr(1).c_str());
            image_view.set(data.image.get());
        } else {
            if (!same)
                replace_source(restore);
            else {
                retain_selection();
                status("Up to date");
            }
            describe();
            gtk_widget_set_visible(rendered, !data.blocks.empty());
            if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(rendered)))
                show_markdown();
            if (!data.outline.items.empty()) {
                gtk_button_set_label(GTK_BUTTON(outline),
                                     data.outline.truncated ? "Outline (160+)" : "Outline");
                gtk_widget_set_visible(outline, true);
                if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(outline)))
                    show_outline(true);
            }
        }
        if (submit && data.pages > 1 && editing_page())
            page_input();
    }
    void load() {
        static std::atomic_flag busy{};
        if (busy.test_and_set()) {
            requested = data.page;
            refresh_pages();
            gtk_widget_set_sensitive(tools, true);
            gtk_widget_set_sensitive(view, true);
            gtk_widget_set_sensitive(bar, true);
            return status("Another file is loading. Retry shortly.");
        }
        approved = true;
        prior_selection = selection_offsets();
        status("Loading…");
        gtk_widget_set_sensitive(read, false);
        if (data.pages > 1) {
            // Drop focus from the search entry before disabling it. Sending
            // it to the page entry would swallow the image zoom shortcuts.
            gtk_widget_grab_focus(data.image ? image_view.scroll : text_scroll);
            gtk_widget_set_sensitive(tools, false);
            gtk_widget_set_sensitive(view, false);
            gtk_widget_set_sensitive(bar, false);
        }
        show_outline(false);
        gtk_widget_set_visible(outline, false);
        data.outline = {};
        // Keep the mode across reloads, never the previous code blocks or copy actions.
        gtk_widget_set_visible(rendered, false);
        gtk_widget_set_visible(wrap, false);
        gtk_widget_set_visible(copy_text, false);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(render_scroll), nullptr);
        data.blocks.clear();
        auto target = requested;
        background<Source>(
            window,
            [name = path, anchor = project, target, kind = format, exact = literal] {
                auto result = exact.empty() ? read_source(name, anchor.get(), target, kind)
                                            : read_ambiguous(exact, name, kind);
                if (anchor && !anchor->current()) {
                    result = {};
                    result.error = "The project folder changed. Load the project again.";
                }
                busy.clear();
                return result;
            },
            [this, target](Source file) {
                // Coalesce repeated page requests. Never display a late page
                // after the reader requested another one.
                if (target != requested) {
                    gtk_widget_set_sensitive(read, true);
                    return load();
                }
                loaded(std::move(file));
            });
    }
    bool page_shortcut(guint key, GdkModifierType mod) {
        const auto mods = mod & gtk_accelerator_get_default_mod_mask();
        if (mods == GDK_CONTROL_MASK && key == GDK_KEY_j) {
            if (awaiting_page_count()) {
                // A user may enter the destination before PDF inspection
                // or enumeration of workbook sheets has finished.
                gtk_label_set_text(GTK_LABEL(page_count), "/ …");
                gtk_widget_set_sensitive(back, false);
                gtk_widget_set_sensitive(forward, false);
                gtk_widget_set_visible(pager, true);
            } else if (data.pages <= 1)
                return false;
            submit_after_load = false;
            gtk_widget_grab_focus(page_number);
            gtk_editable_select_region(GTK_EDITABLE(page_number), 0, -1);
            return true;
        }
        if (mods != GDK_ALT_MASK || data.pages <= 1)
            return false;
        switch (key) {
        case GDK_KEY_Home:
        case GDK_KEY_KP_Home:
            turn(1);
            break;
        case GDK_KEY_End:
        case GDK_KEY_KP_End:
            turn(data.pages);
            break;
        case GDK_KEY_Page_Up:
        case GDK_KEY_KP_Page_Up:
            turn(std::max(1u, requested - 1));
            break;
        case GDK_KEY_Page_Down:
        case GDK_KEY_KP_Page_Down:
            turn(std::min(data.pages, requested + 1));
            break;
        default:
            return false;
        }
        return true;
    }
    bool key(guint key, GdkModifierType mod) {
        bool ctrl = mod & GDK_CONTROL_MASK, alt = mod & GDK_ALT_MASK, shift = mod & GDK_SHIFT_MASK;
        key = gdk_keyval_to_lower(key);
        if (key == GDK_KEY_Escape) {
            if (gtk_widget_get_visible(bar)) {
                clear_hits();
                gtk_widget_set_visible(bar, false);
                gtk_widget_grab_focus(view);
            } else if (gtk_widget_get_visible(outline_panel)) {
                gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(outline), false);
                gtk_widget_grab_focus(gtk_widget_get_visible(render_scroll) ? render_scroll : view);
            } else
                gtk_window_close(GTK_WINDOW(window));
        } else if (ctrl && key == GDK_KEY_r && approved) {
            if (gtk_widget_get_sensitive(read))
                load();
        } else if (page_shortcut(key, mod))
            return true;
        else if (data.image) {
            if (editing_page())
                return false;
            return image_view.key(key, mod);
        } else if (data.offsets.empty() || !gtk_widget_get_sensitive(read))
            return false;
        else if (ctrl && shift && key == GDK_KEY_m && gtk_widget_get_visible(rendered)) {
            auto *toggle = GTK_TOGGLE_BUTTON(rendered);
            gtk_toggle_button_set_active(toggle, !gtk_toggle_button_get_active(toggle));
        } else if (ctrl && key == GDK_KEY_f) {
            source_mode();
            show_find();
        } else if (ctrl && key == GDK_KEY_g) {
            source_mode();
            gtk_widget_grab_focus(go);
            gtk_editable_select_region(GTK_EDITABLE(go), 0, -1);
        } else if (alt && key == GDK_KEY_o && gtk_widget_get_visible(outline)) {
            auto *toggle = GTK_TOGGLE_BUTTON(outline);
            gtk_toggle_button_set_active(toggle, !gtk_toggle_button_get_active(toggle));
        } else if (gtk_widget_get_visible(render_scroll))
            return false;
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
        format = format_for(path, exact_source);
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
        auto *label = path_label =
            add(row, gtk_label_new(literal.empty() ? path.c_str() : literal.c_str()), true);
        gtk_label_set_xalign(GTK_LABEL(label), 0);
        gtk_label_set_selectable(GTK_LABEL(label), true);
        gtk_label_set_wrap(GTK_LABEL(label), true);
        gtk_label_set_wrap_mode(GTK_LABEL(label), PANGO_WRAP_CHAR);
        wrap = add(row, gtk_toggle_button_new_with_label("Wrap"));
        gtk_widget_set_visible(wrap, false);
        gtk_widget_set_tooltip_text(wrap, "Wrap long source lines and hide line numbers");
        g_signal_connect(wrap, "toggled", G_CALLBACK(+[](GtkToggleButton *toggle, Preview *s) {
                             s->wrap_lines(gtk_toggle_button_get_active(toggle));
                         }),
                         this);
        rendered = add(row, gtk_toggle_button_new_with_label("Rendered"));
        gtk_widget_set_visible(rendered, false);
        gtk_widget_set_tooltip_text(rendered, "Read formatted Markdown   Ctrl+Shift+M");
        g_signal_connect(rendered, "toggled",
                         G_CALLBACK(+[](GtkToggleButton *, Preview *s) { s->show_markdown(); }), this);
        outline = add(row, gtk_toggle_button_new_with_label("Outline"));
        gtk_widget_set_visible(outline, false);
        gtk_widget_set_tooltip_text(outline, "Show document headings and symbols   Alt+O");
        g_signal_connect(outline, "toggled", G_CALLBACK(+[](GtkToggleButton *button, Preview *s) {
                             s->show_outline(gtk_toggle_button_get_active(button));
                         }),
                         this);
        button(row, "Copy path", [this] { clip(literal.empty() ? path : literal); });
        copy_text = button(row, "Copy text", [this] { clip(data.text); });
        gtk_widget_set_visible(copy_text, false);
        gtk_widget_set_tooltip_text(copy_text, "Copy the full source text");
        read = button(row, "Read local file", [this] { load(); });
        tools = add(root, box());
        gtk_widget_set_visible(tools, false);
        go = entry(tools, "Line, line:column or range");
        button(tools, "Go", [this] { jump(gtk_editable_get_text(GTK_EDITABLE(go))); });
        button(tools, "Find", [this] { show_find(); });
        where = button(tools, "Copy location", [this] { copy(true); });
        button(tools, "Copy lines", [this] { copy(false); });
        g_signal_connect(go, "activate", G_CALLBACK(+[](GtkEntry *e, Preview *s) {
                             s->jump(gtk_editable_get_text(GTK_EDITABLE(e)));
                         }),
                         this);
        pager = add(root, box());
        gtk_widget_set_visible(pager, false);
        back = button(pager, "Previous page", [this] { turn(requested - 1); });
        gtk_widget_set_tooltip_text(back, "Previous page   Alt+Page Up");
        add(pager, gtk_label_new("Page"));
        page_number = add(pager, gtk_entry_new());
        gtk_editable_set_width_chars(GTK_EDITABLE(page_number), 6);
        gtk_editable_set_max_width_chars(GTK_EDITABLE(page_number), 8);
        gtk_entry_set_max_length(GTK_ENTRY(page_number), 8);
        gtk_entry_set_input_purpose(GTK_ENTRY(page_number), GTK_INPUT_PURPOSE_DIGITS);
        gtk_widget_set_tooltip_text(page_number, "Enter a page number   Ctrl+J");
        g_signal_connect(page_number, "activate",
                         G_CALLBACK(+[](GtkEntry *, Preview *self) { self->page_input(); }), this);
        g_signal_connect(page_number, "changed",
                         G_CALLBACK(+[](GtkEditable *, Preview *self) { self->submit_after_load = false; }),
                         this);
        auto *page_focus = gtk_event_controller_focus_new();
        g_signal_connect(page_focus, "leave", G_CALLBACK(+[](GtkEventControllerFocus *, Preview *self) {
                             self->submit_after_load = false;
                             self->reset_page_number();
                         }),
                         this);
        gtk_widget_add_controller(page_number, page_focus);
        page_count = add(pager, gtk_label_new(nullptr));
        forward = button(pager, "Next page", [this] { turn(requested + 1); });
        gtk_widget_set_tooltip_text(forward, "Next page   Alt+Page Down");
        auto *help =
            add(pager, gtk_label_new("Ctrl+J   Go to page     ·     Alt+Home / End   First / Last"), true);
        gtk_widget_add_css_class(help, "dim-label");
        gtk_label_set_xalign(GTK_LABEL(help), 1);
        bar = add(root, box());
        gtk_widget_set_visible(bar, false);
        find = entry(bar, "Find text");
        gtk_entry_set_max_length(GTK_ENTRY(find), 257);
        matches = add(bar, gtk_label_new(nullptr));
        match_case = add(bar, gtk_check_button_new_with_label("Match case"));
        gtk_check_button_set_active(GTK_CHECK_BUTTON(match_case), true);
        word = add(bar, gtk_check_button_new_with_label("Whole words"));
        for (auto *control : {match_case, word, find})
            g_signal_connect(control, control == find ? "changed" : "toggled",
                             G_CALLBACK(+[](GtkWidget *, Preview *s) { s->search(); }), this);
        g_signal_connect(find, "activate", G_CALLBACK(+[](GtkEntry *, Preview *s) { s->step(1); }), this);
        prev = button(bar, "Prev", [this] { step(-1); });
        next = button(bar, "Next", [this] { step(1); });
        match_count("");
        image_view.build([this](const string &s) { status(s); });
        add(root, image_view.tools);
        gtk_widget_set_visible(image_view.tools, false);
        notice = add(root, gtk_label_new(nullptr));
        gtk_widget_add_css_class(notice, "warning");
        gtk_label_set_wrap(GTK_LABEL(notice), true);
        gtk_widget_set_visible(notice, false);
        auto *info = add(root, box());
        message = add(info, gtk_label_new("Check the local path above before reading this file."), true);
        gtk_label_set_xalign(GTK_LABEL(message), 0);
        details = add(info, gtk_label_new(nullptr));
        gtk_widget_add_css_class(details, "dim-label");
        gtk_widget_set_tooltip_text(details, "Type, displayed size and logical lines");
        gtk_label_set_wrap(GTK_LABEL(message), true);
        gtk_label_set_wrap_mode(GTK_LABEL(message), PANGO_WRAP_WORD_CHAR);
        auto *body = add(root, box());
        outline_panel = add(body, gtk_scrolled_window_new());
        gtk_widget_set_visible(outline_panel, false);
        gtk_widget_set_hexpand(outline_panel, false);
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(outline_panel), GTK_POLICY_NEVER,
                                       GTK_POLICY_AUTOMATIC);
        gtk_widget_set_size_request(outline_panel, 220, -1);
        // Give the text view the actual scroll adjustments. A surrounding
        // stack makes GTK insert a viewport, so Go and Find move the
        // selection without revealing it when focus is in an entry.
        text_scroll = add(body, gtk_scrolled_window_new(), true);
        gtk_widget_set_vexpand(text_scroll, true);
        gtk_widget_set_focusable(text_scroll, true);
        render_scroll = add(body, gtk_scrolled_window_new(), true);
        gtk_widget_set_visible(render_scroll, false);
        gtk_widget_set_vexpand(render_scroll, true);
        gtk_widget_set_focusable(render_scroll, true);
        add(body, image_view.scroll, true);
        gtk_widget_set_focusable(image_view.scroll, true);
        gtk_widget_set_visible(image_view.scroll, false);
        gtk_widget_set_vexpand(image_view.scroll, true);
        gtk_source_init();
        view = gtk_source_view_new();
        gtk_source_view_set_show_line_numbers(GTK_SOURCE_VIEW(view), true);
        gtk_source_view_set_tab_width(GTK_SOURCE_VIEW(view), 4);
        buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
        if (format == Format::Table || format == Format::Workbook) {
            gtk_text_buffer_create_tag(buffer, "table-font", "family", "Noto Sans Mono CJK SC, monospace",
                                       nullptr);
            g_autoptr(PangoLayout) sample = gtk_widget_create_pango_layout(view, nullptr);
            g_autoptr(PangoFontDescription) face =
                pango_font_description_from_string("Noto Sans Mono CJK SC, monospace 30");
            pango_layout_set_font_description(sample, face);
            auto width = [&](const char *ch) {
                int value;
                pango_layout_set_text(sample, ch, -1);
                pango_layout_get_size(sample, &value, nullptr);
                return value;
            };
            int cell = width("A");
            // Use a Latin box rule. Shrinking the full-width CJK stroke to
            // half height loses it entirely on some Cairo renderers.
            constexpr auto *rule_face = "DejaVu Sans Mono, monospace";
            pango_font_description_set_family(face, rule_face);
            pango_layout_set_font_description(sample, face);
            double ratio = double(cell) / std::max(1, width("─"));
            gtk_text_buffer_create_tag(buffer, "table-rule", "family", rule_face, "scale",
                                       std::clamp(ratio, 0.5, 1.5), nullptr);
        }
        match = gtk_text_buffer_create_tag(buffer, "preview-match", "background", "#f5db83", "foreground",
                                           "#352809", nullptr);
        current = gtk_text_buffer_create_tag(buffer, "preview-current", "background", "#155387", "foreground",
                                             "#ffffff", "underline", PANGO_UNDERLINE_SINGLE, nullptr);
        gtk_text_buffer_set_enable_undo(buffer, false);
        gtk_source_buffer_set_highlight_matching_brackets(GTK_SOURCE_BUFFER(buffer), false);
        auto *styles = gtk_source_style_scheme_manager_get_default();
        if (auto *dark = gtk_source_style_scheme_manager_get_scheme(styles, "Adwaita-dark"))
            gtk_source_buffer_set_style_scheme(GTK_SOURCE_BUFFER(buffer), dark);
        gtk_text_view_set_editable(GTK_TEXT_VIEW(view), false);
        gtk_text_view_set_monospace(GTK_TEXT_VIEW(view), true);
        gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_NONE);
        // Excerpt collections and Git actions can reopen a path without
        // the project handle. Keep them in ordinary local previews only.
        if (!project && format == Format::Source)
            add(tools, excerpt::menu(
                           parent, [this] { return path; }, view, [this] { return selection(); },
                           [this](const string &text) { status(text); }));
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(text_scroll), view);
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
        gtk_window_present(GTK_WINDOW(window));
        if (!confirm)
            load();
    }
};

} // namespace

void local::preview_selected_file(GtkWindow *parent, const string &path) {
    if (!valid_path(path))
        return;
    auto *preview = new Preview;
    preview->path = fs::path(path).lexically_normal().string();
    preview->build(parent, false);
}

void preview_reference(GtkWindow *parent, const string &path, int line, int column, int last,
                       std::shared_ptr<const local::ProjectRoot> root) {
    if (!root || !root->contains(path))
        return;
    auto *p = new Preview;
    p->project = std::move(root);
    p->path = path;
    p->exact_source = line > 0;
    p->line = std::max(1, line);
    p->last = line > 0 ? std::max(line, last) : 1;
    p->column = line > 0 ? std::max(0, column) : 0;
    p->reported = p->position();
    p->build(parent, true);
    if (line > 0 && p->format != Format::Source)
        p->status("Source locations do not map to converted pages. Check the local path before reading.");
    else if (line > 0)
        p->status("Reported position " + p->reported + ". Check the local path before reading.");
}

void preview_file(GtkWindow *parent, const string &path, int line, int column, const string &literal_suffix,
                  int last) {
    if (!valid_path(path) || literal_suffix.find('/') != string::npos || !valid_path(path + literal_suffix))
        return;
    auto *p = new Preview;
    p->path = fs::path(path).lexically_normal().string();
    if (!literal_suffix.empty()) {
        if (line > 0)
            p->literal = p->path + literal_suffix;
        else
            p->path += literal_suffix;
    }
    p->exact_source = line > 0;
    p->line = std::max(1, line);
    p->last = std::max(p->line, last);
    // A tool may report bytes instead of Unicode columns. Display this only as a hint.
    p->build(parent, true);
    if (!p->literal.empty()) {
        auto detail = p->format == Format::Source ? " at line " + to_string(line) : " as a document";
        if (column > 0 && p->format == Format::Source)
            detail += ", reported column " + to_string(column);
        p->status("Read the exact filename above. Only if missing, open " + p->path + detail + ".");
    } else if (line > 0 && p->format != Format::Source)
        p->status("Source locations do not map to converted pages. Check the local path before reading.");
    else if (column > 0)
        p->status("Reported column " + to_string(column) + ". Check local path before reading.");
}
} // namespace temper
