#include "codex_ui.hpp"
#include "codex_navigation.hpp"
#include "file_access.hpp"
#include "files.hpp"
#include "ui.hpp"
#include <algorithm>
#include <filesystem>
#include <memory>
#include <stdexcept>

namespace temper::codex {
namespace {
using namespace std;
using namespace ui;
namespace fs = std::filesystem;
constexpr size_t page_size = 48;
constexpr auto none = Navigation::none;
void set(GtkWidget *w, const string &text) {
    gtk_label_set_text(GTK_LABEL(w), text.c_str());
}
void highlight(GtkWidget *widget, bool selected) {
    if (selected)
        gtk_widget_add_css_class(widget, "tab-active");
    else
        gtk_widget_remove_css_class(widget, "tab-active");
}
string snippet(string text) {
    if (text.size() > 200) {
        size_t n = 200;
        while (n && (text[n] & 0xc0) == 0x80)
            --n;
        text.resize(n);
        text += "…";
    }
    for (auto &c : text)
        if (c == '\r' || c == '\n' || c == '\t')
            c = ' ';
    return text;
}
string when(int64_t timestamp) {
    g_autoptr(GDateTime) date = timestamp > 0 ? g_date_time_new_from_unix_local(timestamp) : nullptr;
    return date ? take(g_date_time_format(date, "%Y-%m-%d  %H:%M")) : "Local session";
}
string role(const Message &m) {
    if (m.role == "user")
        return "You";
    if (m.role == "change")
        return "File change" + (m.status.empty() ? "" : " · " + m.status);
    return "Codex";
}
GtkWidget *item(GtkWidget *parent, const string &title, const string &caption, Action fn) {
    auto *w = add(parent, styled(button("", std::move(fn)), "flat"));
    auto *content = column(3);
    add(content, label(title, "heading"));
    add(content, label(caption, "muted"));
    gtk_button_set_child(GTK_BUTTON(w), content);
    gtk_widget_set_tooltip_text(w, title.c_str());
    return w;
}
using Root = shared_ptr<const local::ProjectRoot>;
struct Result {
    Root anchored;
    Page page;
    Conversation chat;
    Index index;
    string error;
};
Result load(const string &project, const string &id, const string &cursor, const atomic_bool &cancelled,
            Root anchor) {
    Result result;
    try {
        if (!anchor)
            anchor = local::ProjectRoot::open(project);
        if (!anchor)
            throw runtime_error("Choose an existing local directory without symbolic links.");
        auto verify = [&] {
            if (!anchor->current())
                throw runtime_error("The project directory changed. Load its sessions again.");
        };
        verify();
        auto raw = request(project, id, cursor, cancelled);
        verify();
        result.anchored = std::move(anchor);
        if (cancelled)
            return {};
        if (id.empty())
            result.page = parse_list(raw, project);
        else {
            result.chat = parse_read(raw, project, id);
            result.index = index_files(project, result.chat.messages);
        }
    } catch (const exception &e) {
        result.error = e.what();
    }
    return result;
}

struct Browser {
    GtkWindow *window{};
    GtkWidget *root{}, *heading{}, *setup{}, *entry{}, *load_button{}, *sessions{}, *session_list{},
        *session_count{}, *back_page{}, *more{}, *reader{}, *file_tab{}, *message_tab{}, *query{}, *changed{},
        *last{}, *results{}, *results_scroll{}, *counts{}, *previous{}, *next{}, *details{}, *title{},
        *subtitle{}, *role_line{}, *body{}, *tools{}, *older{}, *newer{}, *pin{}, *refs{}, *jump{},
        *copy_location{}, *preview{}, *status{}, *stop{}, *spinner{}, *refresh{}, *session_back{};
    GtkWidget *pending{}, *review_bar{}, *progress{}, *checklist{}, *review{}, *change{}, *following{},
        *advance{};
    shared_ptr<atomic_bool> running;
    Root anchored;
    string project;
    Page page;
    vector<string> cursors;
    Navigation nav;
    bool files = true, resetting = false, showing_change = false;
    vector<size_t> matches;
    size_t start = 0;
    vector<pair<GtkWidget *, size_t>> rows;
    ~Browser() {
        if (running)
            *running = true;
    }
    void say(const string &text, bool error = false) {
        set(status, text);
        gtk_widget_set_tooltip_text(status, text.c_str());
        if (error)
            gtk_widget_add_css_class(status, "error");
        else
            gtk_widget_remove_css_class(status, "error");
    }
    void busy(bool yes) {
        if (yes) {
            visible(stop, true);
            gtk_widget_grab_focus(stop);
        }
        for (auto *w : {setup, sessions, reader, session_back, refresh, checklist})
            gtk_widget_set_sensitive(w, !yes);
        visible(stop, yes);
        gtk_spinner_set_spinning(GTK_SPINNER(spinner), yes);
        visible(spinner, yes);
    }
    void cancel() {
        if (!running)
            return;
        *running = true;
        running.reset();
        busy(false);
        say("Cancelled. No new results loaded.");
    }

    // Each request owns its own cancellation token. A late result can
    // never replace a more recent conversation, even after cancellation.
    void fetch(string dir, string id, vector<string> pages, bool fresh = false) {
        if (running)
            return;
        bool listing = id.empty();
        auto token = running = make_shared<atomic_bool>(false);
        busy(true);
        say(listing ? "Reading local Codex sessions…" : "Reading conversation and indexing references…");
        local::background<Result>(
            GTK_WIDGET(window),
            [dir, id, cursor = pages.back(), token, anchor = fresh ? Root{} : anchored] {
                return load(dir, id, cursor, *token, anchor);
            },
            [this, token, dir, listing, pages](Result r) {
                if (token != running || *token)
                    return;
                running.reset();
                busy(false);
                if (!r.error.empty())
                    return say(r.error, true);
                if (listing) {
                    anchored = std::move(r.anchored);
                    project = dir;
                    cursors = pages;
                    page = std::move(r.page);
                    show_sessions();
                    return;
                }
                bool reload = !nav.chat.thread.id.empty();
                bool kept = nav.replace(std::move(r.chat), std::move(r.index));
                visible(setup, false);
                visible(sessions, false);
                visible(reader, true);
                visible(session_back, true);
                visible(refresh, true);
                set(heading, nav.chat.thread.title);
                gtk_widget_set_tooltip_text(heading, project.c_str());
                if (!reload)
                    mode(!nav.index.files.empty());
                else
                    populate(true);
                if (!kept)
                    say("The previous selection changed. Check the updated references.", true);
                else if (nav.chat.truncated || nav.index.truncated)
                    say("Partial view. Some messages or file references are omitted.", true);
                else
                    say("Read-only   ·   " + project + "   ·   Ctrl+F to filter   ·   F5 to refresh");
            });
    }
    void load_sessions() {
        string dir = gtk_editable_get_text(GTK_EDITABLE(entry));
        if (dir.size() > 4095 || !local::valid_path(dir))
            return say("Enter an absolute local project directory.", true);
        auto path = fs::path(dir).lexically_normal();
        if (!path.has_filename())
            path = path.parent_path();
        if (path == path.root_path() || ranges::find(path, fs::path(".git")) != path.end())
            return say("Choose a project folder outside .git, not the filesystem root.", true);
        gtk_editable_set_text(GTK_EDITABLE(entry), path.c_str());
        fetch(path.string(), {}, {""}, true);
    }
    void show_sessions() {
        nav = {};
        visible(progress, false);
        visible(checklist, false);
        matches.clear();
        rows.clear();
        clear(results);
        clear(refs);
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(body)), "", -1);
        visible(setup, true);
        visible(reader, false);
        visible(sessions, true);
        visible(session_back, false);
        visible(refresh, false);
        set(heading, "Codex conversations");
        set(session_count, to_string(page.threads.size()) +
                               (page.threads.size() == 1 ? " session on page " : " sessions on page ") +
                               to_string(cursors.size()) + "   ·   " + project);
        gtk_widget_set_sensitive(back_page, cursors.size() > 1);
        bool can_more =
            !page.next.empty() && cursors.size() < 128 && ranges::find(cursors, page.next) == cursors.end();
        gtk_widget_set_sensitive(more, can_more);
        clear(session_list);
        for (const auto &thread : page.threads) {
            auto id = thread.id;
            item(session_list, thread.title, when(thread.updated) + "   ·   " + id,
                 [this, id] { fetch(project, id, cursors); });
        }
        if (auto *first = gtk_widget_get_first_child(session_list))
            gtk_widget_grab_focus(first);
        if (page.threads.empty())
            add(session_list, pad(label(can_more ? "No matches here. Check the next page."
                                                 : "No indexed Codex conversations for this directory."),
                                  12));
        say("Select a session to read its messages. Codex will not resume it or submit a prompt.");
    }
    void reload() {
        if (in_chat())
            fetch(project, nav.chat.thread.id, cursors);
        else
            load_sessions();
    }
    bool in_chat() const { return !nav.chat.thread.id.empty(); }
    void mode(bool by_file) {
        files = by_file;
        highlight(file_tab, files);
        highlight(message_tab, !files);
        resetting = true;
        gtk_editable_set_text(GTK_EDITABLE(query), "");
        gtk_entry_set_placeholder_text(GTK_ENTRY(query), files ? "Filter file paths" : "Search messages");
        gtk_check_button_set_active(GTK_CHECK_BUTTON(changed), false);
        gtk_check_button_set_active(GTK_CHECK_BUTTON(last), false);
        gtk_check_button_set_active(GTK_CHECK_BUTTON(pending), false);
        visible(pending, files);
        resetting = false;
        populate(true);
    }
    size_t selected() const { return files ? nav.file : nav.message; }

    void populate(bool keep) {
        if (resetting || !in_chat())
            return;
        auto &chat = nav.chat;
        auto &index = nav.index;
        gtk_button_set_label(GTK_BUTTON(file_tab), ("Files  " + to_string(index.files.size())).c_str());
        gtk_button_set_label(GTK_BUTTON(message_tab),
                             ("Messages  " + to_string(chat.messages.size())).c_str());
        auto total = nav.changed.size() - ranges::count(nav.changed, none);
        visible(progress, total > 0);
        visible(checklist, total > 0);
        set(progress, to_string(ranges::count(nav.reviewed, true)) + " / " + to_string(total) + " reviewed");
        matches = nav.filter(files, gtk_editable_get_text(GTK_EDITABLE(query)),
                             gtk_check_button_get_active(GTK_CHECK_BUTTON(changed)),
                             gtk_check_button_get_active(GTK_CHECK_BUTTON(last)),
                             gtk_check_button_get_active(GTK_CHECK_BUTTON(pending)));
        auto it = ranges::find(matches, selected());
        start = keep && it != matches.end() ? size_t(it - matches.begin()) / page_size * page_size : 0;
        draw_rows();
    }
    void draw_rows() {
        rows.clear();
        clear(results);
        auto count = matches.size();
        size_t end = min(start + page_size, count);
        set(counts,
            count ? to_string(start + 1) + "–" + to_string(end) + " of " + to_string(count) : "No matches");
        gtk_widget_set_sensitive(previous, start > 0);
        gtk_widget_set_sensitive(next, end < count);
        visible(details, count != 0);
        if (!count) {
            add(results,
                pad(label(files ? "No matching file references" : "No matching messages", "muted"), 8));
            return;
        }
        auto pick = matches[start];
        for (size_t at = start; at < end; ++at) {
            size_t i = matches[at];
            string name, note;
            if (files) {
                auto &f = nav.index.files[i];
                name = f.path;
                note = to_string(f.mentions.size()) + (f.mentions.size() == 1 ? " reference" : " references");
                if (nav.changed[i] != none)
                    note += "   ·   " + (nav.reviewed[i] ? string("Reviewed") : string("Change")) + " · " +
                            nav.chat.messages[nav.changed[i]].status;
            } else {
                auto &m = nav.chat.messages[i];
                name = "#" + to_string(i + 1) + "   " + role(m);
                note = snippet(m.text);
            }
            auto *w = item(results, name, note, [this, i] { choose(i); });
            if (selected() == i)
                pick = i;
            rows.emplace_back(w, i);
        }
        choose(pick);
        auto *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(results_scroll));
        gtk_adjustment_set_value(adj, 0);
        // Bring a target outside the visible part of a page into view once
        // GTK has allocated all rows. Keep focus in the filter during typing.
        auto *focus = gtk_window_get_focus(window);
        if (focus && gtk_widget_is_ancestor(focus, query))
            return;
        for (auto [w, i] : rows)
            if (i == pick)
                gtk_widget_grab_focus(w);
    }
    void choose(size_t i) {
        showing_change = false;
        if (files)
            nav.select(i);
        else
            nav.message = i;
        for (auto [w, id] : rows)
            highlight(w, i == id);
        detail();
    }
    size_t displayed() const { return showing_change ? nav.changed[nav.file] : nav.message; }
    void to_message() {
        nav.message = displayed();
        mode(false);
    }
    void detail() {
        const auto &chat = nav.chat;
        const auto &m = chat.messages[displayed()];
        set(role_line, role(m) + "    ·    Message " + to_string(displayed() + 1) + " of " +
                           to_string(chat.messages.size()));
        visible(tools, files);
        visible(review_bar, files && nav.changed[nav.file] != none);
        if (files && nav.changed[nav.file] != none) {
            gtk_button_set_label(GTK_BUTTON(change), showing_change ? "Back to reference" : "Latest change");
            gtk_button_set_label(GTK_BUTTON(review),
                                 nav.reviewed[nav.file] ? "Mark unreviewed" : "Mark reviewed");
            bool has_next = nav.next_pending(nav.file) != none;
            visible(following, has_next);
            visible(advance, has_next && !nav.reviewed[nav.file]);
        }
        visible(refs, !files);
        visible(preview, files);
        visible(copy_location, files);
        visible(jump, files);
        if (files) {
            const auto &file = nav.index.files[nav.file];
            auto pos = nav.position(nav.file);
            auto n = file.mentions.size();
            auto loc = file.path + location(nav.current());
            set(title, loc);
            gtk_widget_set_tooltip_text(title, loc.c_str());
            bool locked = nav.choices[nav.file].has_value();
            set(subtitle, string(showing_change ? "Latest change    ·    Reference " : "Reference ") +
                              to_string(pos + 1) + " of " + to_string(n) +
                              (locked ? "    ·    Pinned" : "    ·    Following latest"));
            gtk_button_set_label(GTK_BUTTON(pin), locked ? "Follow latest" : "Pin reference");
            gtk_widget_set_sensitive(older, pos > 0);
            gtk_widget_set_sensitive(newer, pos + 1 < n);
        } else {
            set(title, "Conversation");
            gtk_widget_set_tooltip_text(title, nullptr);
            set(subtitle, "Turn   " + m.turn);
            clear(refs);
            auto links = nav.related(nav.message);
            if (!links.empty()) {
                auto *menu = gtk_menu_button_new();
                gtk_menu_button_set_label(GTK_MENU_BUTTON(menu),
                                          ("Referenced files  " + to_string(links.size())).c_str());
                auto *popover = gtk_popover_new();
                auto *items = column(2);
                auto *list = scroll(items);
                gtk_widget_set_size_request(list, 310, min<int>(280, int(links.size()) * 43));
                gtk_popover_set_child(GTK_POPOVER(popover), list);
                gtk_menu_button_set_popover(GTK_MENU_BUTTON(menu), popover);
                for (auto i : links) {
                    auto &f = nav.index.files[i];
                    auto it = ranges::find(f.mentions, nav.message, &Mention::message);
                    auto *w = styled(button("",
                                            [this, i, popover] {
                                                gtk_popover_popdown(GTK_POPOVER(popover));
                                                nav.open_from_message(i);
                                                mode(true);
                                            }),
                                     "flat");
                    gtk_button_set_child(GTK_BUTTON(w), label(f.path + location(*it)));
                    add(items, w);
                }
                add(refs, menu);
            }
        }
        auto *view = GTK_TEXT_VIEW(body);
        gtk_text_view_set_monospace(view, m.role == "change");
        auto *buffer = gtk_text_view_get_buffer(view);
        gtk_text_buffer_set_text(buffer, m.text.c_str(), int(m.text.size()));
        GtkTextIter begin;
        gtk_text_buffer_get_start_iter(buffer, &begin);
        gtk_text_buffer_place_cursor(buffer, &begin);
        gtk_text_view_scroll_to_mark(view, gtk_text_buffer_get_insert(buffer), 0., true, 0., 0.);
    }
    void step(int delta) {
        if (!in_chat() || matches.empty())
            return;
        if (files) {
            if (nav.move(delta)) {
                showing_change = false;
                detail();
            }
            return;
        }
        move_row(delta);
    }
    void pin_here() {
        showing_change = false;
        if (nav.choices[nav.file])
            nav.follow();
        else
            nav.select(nav.file, nav.position(nav.file));
        detail();
    }
    bool reviewable() const {
        return in_chat() && files && !matches.empty() && nav.changed[nav.file] != none && !running;
    }
    void show_change() {
        if (!reviewable())
            return;
        showing_change = !showing_change;
        detail();
    }
    void mark() {
        if (!reviewable() || !nav.toggle_review(nav.file))
            return;
        bool stay = showing_change && !gtk_check_button_get_active(GTK_CHECK_BUTTON(pending));
        populate(true);
        if (stay)
            show_change();
        if (gtk_check_button_get_active(GTK_CHECK_BUTTON(pending)))
            gtk_widget_grab_focus(query);
    }
    void next_pending(bool mark_current) {
        if (!files || !in_chat() || running)
            return;
        auto i = nav.next_pending(matches.empty() ? none : nav.file);
        if (i == none)
            return;
        if (mark_current && (!reviewable() || nav.reviewed[nav.file] || !nav.toggle_review(nav.file)))
            return;
        nav.select(i);
        mode(true);
        show_change();
    }
    void copy_checklist() {
        auto text = nav.checklist();
        if (!text.empty())
            copy(root, text);
    }
    void move_row(int delta) {
        auto it = ranges::find(matches, selected());
        if (it == matches.end() || (delta < 0 && it == matches.begin()) ||
            (delta > 0 && it + 1 == matches.end()))
            return;
        auto index = size_t(it + delta - matches.begin());
        if (index / page_size != start / page_size) {
            start = index / page_size * page_size;
            if (files)
                nav.select(matches[index]);
            else
                nav.message = matches[index];
            draw_rows();
        } else {
            choose(matches[index]);
            gtk_widget_grab_focus(rows[index - start].first);
        }
    }
    void open_source() {
        const auto &ref = nav.current();
        auto name = fs::path(project) / nav.index.files[nav.file].path;
        preview_reference(window, name.string(), ref.line, ref.column, ref.last, anchored);
    }
    bool key(guint key, GdkModifierType state) {
        auto mods = state & gtk_accelerator_get_default_mod_mask();
        key = gdk_keyval_to_lower(key);
        if (running)
            return false;
        if (!mods && key == GDK_KEY_F5) {
            reload();
            return true;
        }
        if (!in_chat())
            return false;
        auto *focus = gtk_window_get_focus(window);
        if (!mods && (key == GDK_KEY_Up || key == GDK_KEY_Down) && focus &&
            gtk_widget_is_ancestor(focus, results)) {
            move_row(key == GDK_KEY_Up ? -1 : 1);
            return true;
        }
        if (mods == GDK_CONTROL_MASK && key == GDK_KEY_f) {
            gtk_widget_grab_focus(query);
            gtk_editable_select_region(GTK_EDITABLE(query), 0, -1);
        } else if (mods == GDK_CONTROL_MASK && (key == GDK_KEY_1 || key == GDK_KEY_2))
            mode(key == GDK_KEY_1);
        else if (mods == GDK_ALT_MASK && (key == GDK_KEY_Left || key == GDK_KEY_Right))
            step(key == GDK_KEY_Left ? -1 : 1);
        else if (files && !matches.empty() && mods == GDK_CONTROL_MASK && key == GDK_KEY_j)
            to_message();
        else if (mods == GDK_CONTROL_MASK && key == GDK_KEY_g)
            show_change();
        else if (mods == GDK_CONTROL_MASK && key == GDK_KEY_k)
            copy_checklist();
        else if (mods == GDK_CONTROL_MASK && key == GDK_KEY_r)
            mark();
        else if (mods == GDK_CONTROL_MASK && key == GDK_KEY_n)
            next_pending(false);
        else if (mods == (GDK_CONTROL_MASK | GDK_SHIFT_MASK) && key == GDK_KEY_n)
            next_pending(true);
        else if (files && !matches.empty() && mods == GDK_CONTROL_MASK && key == GDK_KEY_d)
            open_source();
        else if (files && !matches.empty() && mods == GDK_CONTROL_MASK && key == GDK_KEY_l)
            copy(root, nav.index.files[nav.file].path + location(nav.current()));
        else
            return false;
        return true;
    }
    void build_reader() {
        reader = add(root, expand(row(16), true));
        auto *left = add(reader, column(7));
        gtk_widget_set_size_request(left, 320, -1);
        gtk_widget_set_hexpand(left, false);
        auto *tabs = add(left, row(4));
        file_tab = add(tabs, expand(button("Files", [this] { mode(true); }, "Files   Ctrl+1")));
        message_tab = add(tabs, expand(button("Messages", [this] { mode(false); }, "Messages   Ctrl+2")));
        query = add(left, gtk_entry_new());
        gtk_entry_set_max_length(GTK_ENTRY(query), 256);
        connect(query, "changed", [this] { populate(false); });
        connect(query, "activate", [this] {
            if (!rows.empty()) {
                choose(rows.front().second);
                gtk_widget_grab_focus(rows.front().first);
            }
        });
        auto *filters = add(left, row(10));
        changed = add(filters, gtk_check_button_new_with_label("Changes only"));
        last = add(filters, gtk_check_button_new_with_label("Last turn"));
        pending = add(filters, gtk_check_button_new_with_label("Pending"));
        gtk_widget_set_tooltip_text(pending, "Only files with unreviewed changes");
        for (auto *check : {changed, last, pending})
            connect(check, "toggled", [this] { populate(false); });
        results = column(3);
        results_scroll = add(left, scroll(results));
        auto *pages = add(left, row(4));
        counts = add(pages, expand(label("", "muted")));
        previous = add(pages, icon("go-previous-symbolic", "Previous page", [this] {
                           if (start >= page_size) {
                               start -= page_size;
                               draw_rows();
                           }
                       }));
        next = add(pages, icon("go-next-symbolic", "Next page", [this] {
                       if (start + page_size < matches.size()) {
                           start += page_size;
                           draw_rows();
                       }
                   }));
        add(reader, gtk_separator_new(GTK_ORIENTATION_VERTICAL));
        details = add(reader, expand(column(10), true));
        title = add(details, label("", "title"));
        gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_MIDDLE);
        gtk_label_set_selectable(GTK_LABEL(title), true);
        subtitle = add(details, label("", "muted"));
        tools = add(details, row());
        older = add(tools, button("Older", [this] { step(-1); }, "Previous reference   Alt+Left"));
        newer = add(tools, button("Newer", [this] { step(1); }, "Next reference   Alt+Right"));
        pin = add(tools, button(
                             "Pin reference", [this] { pin_here(); },
                             "Keep the selected location when the thread is refreshed"));
        jump = add(tools, button("View message", [this] { to_message(); }, "View this message   Ctrl+J"));
        auto *meta = add(details, row());
        role_line = add(meta, expand(label("", "accent")));
        refs = add(meta, row());
        body = gtk_text_view_new();
        auto *view = GTK_TEXT_VIEW(body);
        gtk_text_view_set_editable(view, false);
        gtk_text_view_set_cursor_visible(view, false);
        gtk_text_view_set_wrap_mode(view, GTK_WRAP_WORD_CHAR);
        gtk_text_view_set_top_margin(view, 18);
        gtk_text_view_set_bottom_margin(view, 18);
        gtk_text_view_set_left_margin(view, 18);
        gtk_text_view_set_right_margin(view, 18);
        gtk_text_view_set_pixels_below_lines(view, 3);
        gtk_accessible_update_property(GTK_ACCESSIBLE(body), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                       "Original message", -1);
        auto *text_frame = add(details, scroll(body));
        gtk_scrolled_window_set_has_frame(GTK_SCROLLED_WINDOW(text_frame), true);
        review_bar = add(details, row());
        change = add(review_bar, button(
                                     "Latest change", [this] { show_change(); },
                                     "Toggle latest change without moving the file reference   Ctrl+G"));
        review = add(review_bar, button(
                                     "Mark reviewed", [this] { mark(); },
                                     "Toggle review for this file in the open conversation   Ctrl+R"));
        following = add(review_bar, button(
                                        "Next pending", [this] { next_pending(false); },
                                        "Next unreviewed change across all paths   Ctrl+N"));
        advance = add(review_bar, button(
                                      "Review & next", [this] { next_pending(true); },
                                      "Mark reviewed and go to the next pending file   Ctrl+Shift+N"));
        auto *actions = add(details, row());
        add(actions, button("Copy message", [this] { copy(root, nav.chat.messages[displayed()].text); }));
        copy_location =
            add(actions, button(
                             "Copy location",
                             [this] { copy(root, nav.index.files[nav.file].path + location(nav.current())); },
                             "Copy project-relative file and location   Ctrl+L"));
        preview = add(actions, styled(button(
                                          "Preview file", [this] { open_source(); },
                                          "Check the local path before reading   Ctrl+D"),
                                      "suggested-action"));
        visible(reader, false);
    }
    void build(GtkWindow *parent, const string &directory) {
        root = pad(column(12), 18);
        window = dialog(parent, "Codex · Project conversations", 1040, 650, root);
        auto *top = add(root, row(10));
        session_back = add(top, button("Sessions", [this] { show_sessions(); }));
        heading = add(top, expand(label("Codex conversations", "title")));
        progress = add(top, label("", "good"));
        gtk_label_set_ellipsize(GTK_LABEL(progress), PANGO_ELLIPSIZE_NONE);
        checklist = add(top, button(
                                 "Copy checklist", [this] { copy_checklist(); },
                                 "Copy all indexed changes as a Markdown checklist   Ctrl+K"));
        visible(progress, false);
        visible(checklist, false);
        refresh = add(top, button("Refresh", [this] { reload(); }, "Reload conversation   F5"));
        visible(session_back, false);
        visible(refresh, false);
        add(top, label("READ ONLY", "good"));
        add(top, icon("window-close-symbolic", "Close   Esc", [this] { gtk_window_destroy(window); }));

        setup = add(root, column(9));
        auto *dir = add(setup, row());
        entry = add(dir, expand(gtk_entry_new()));
        gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "Absolute project directory");
        gtk_editable_set_text(GTK_EDITABLE(entry), directory.c_str());
        connect(entry, "activate", [this] { load_sessions(); });
        connect(entry, "changed", [this] {
            if (project.empty() || project == gtk_editable_get_text(GTK_EDITABLE(entry)))
                return;
            project.clear();
            anchored.reset();
            cursors.clear();
            page = {};
            clear(session_list);
            gtk_widget_set_sensitive(back_page, false);
            gtk_widget_set_sensitive(more, false);
            set(session_count, "Project sessions");
            say("Press Enter to load the new project.");
        });
        load_button =
            add(dir, styled(button("Load sessions", [this] { load_sessions(); }), "suggested-action"));
        add(setup, label("Uses the installed Codex app-server. Only open a session for a project you trust.",
                         "muted"));
        sessions = add(root, expand(column(8), true));
        auto *bar = add(sessions, row());
        session_count = add(bar, expand(label("Project sessions", "heading")));
        back_page = add(bar, button("Previous", [this] {
                            if (cursors.size() > 1) {
                                auto pages = cursors;
                                pages.pop_back();
                                fetch(project, {}, std::move(pages));
                            }
                        }));
        more = add(bar, button("Next", [this] {
                       if (!page.next.empty()) {
                           auto pages = cursors;
                           pages.push_back(page.next);
                           fetch(project, {}, std::move(pages));
                       }
                   }));
        gtk_widget_set_sensitive(back_page, false);
        gtk_widget_set_sensitive(more, false);
        session_list = column(6);
        add(sessions, scroll(session_list));
        auto *intro = add(session_list, pad(styled(column(10), "card"), 8));
        add(intro, label("Find a file in a conversation", "heading"));
        add(intro, label("Load this project's sessions and choose one to index its messages and changes."));
        add(intro,
            label("Explore references, jump to the original message or open a local preview.", "muted"));
        add(intro, label("No prompt is sent. Local source files are read only after confirmation.", "muted"));
        build_reader();

        auto *footer = add(root, styled(row(8), "footer"));
        spinner = add(footer, gtk_spinner_new());
        status =
            add(footer, expand(label("Check the directory, then press Enter to load sessions.", "muted")));
        stop = add(footer, button("Cancel", [this] { cancel(); }));
        busy(false);
        auto *keys = gtk_event_controller_key_new();
        gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
        g_signal_connect(keys, "key-pressed",
                         G_CALLBACK(+[](GtkEventControllerKey *, guint key, guint, GdkModifierType state,
                                        Browser *self) -> gboolean { return self->key(key, state); }),
                         this);
        gtk_widget_add_controller(GTK_WIDGET(window), keys);
        g_object_set_data_full(G_OBJECT(window), "temper-codex", this,
                               [](gpointer p) { delete static_cast<Browser *>(p); });
        gtk_window_present(window);
        gtk_widget_grab_focus(entry);
    }
};
} // namespace

void browse(GtkWindow *parent, const std::string &project) {
    (new Browser)->build(parent, project);
}
} // namespace temper::codex
