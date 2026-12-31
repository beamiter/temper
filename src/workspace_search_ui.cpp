#include "workspace_search_ui.hpp"
#include "file_access.hpp"
#include "ui.hpp"
#include "workspace_search.hpp"
#include <algorithm>
#include <utility>

namespace temper::workspace {
namespace {
using namespace std;
using namespace ui;
using search::Hit;
constexpr size_t max_hits = 240;

void caption(GtkWidget *w, const string &text) {
    gtk_label_set_text(GTK_LABEL(w), text.c_str());
    gtk_widget_set_tooltip_text(w, text.empty() ? nullptr : text.c_str());
}

string line(string s) {
    ranges::replace_if(s, [](char ch) { return ch == '\t' || ch == '\n' || ch == '\r'; }, ' ');
    return s;
}
string name(const Hit &h) {
    return line(h.title.empty() ? h.kind + " conversation" : h.title);
}
string source(const Hit &h) {
    if (h.source == "ImportedHistory")
        return "Imported history";
    if (h.source == "ProviderHistory")
        return "Provider history";
    if (h.source == "ApiMessage")
        return "API message";
    if (h.source == "NativeTurn")
        return "Native turn";
    return h.source;
}

struct Browser {
    GtkWindow *win{};
    GtkWidget *entry{}, *archive{}, *scope{}, *limit{}, *count{}, *more{}, *list{}, *title{}, *open{},
        *metadata{}, *text{}, *hint{}, *coverage{}, *status{}, *cancel{}, *spinner{}, *clear{}, *clipped{};
    GtkWidget *filter_toggle{}, *filter_panel{}, *provider{}, *project{}, *kind{}, *attention{}, *running{},
        *pinned{};
    vector<Hit> hits;
    optional<int64_t> next;
    string conversation;
    shared_ptr<atomic_bool> token;
    bool reading = false, showing = false;

    ~Browser() { stop(); }
    void stop() {
        if (token)
            *token = true;
        token.reset();
        reading = false;
    }
    void say(const string &message, bool error = false) {
        caption(status, message);
        if (error)
            gtk_widget_add_css_class(status, "error");
        else
            gtk_widget_remove_css_class(status, "error");
    }
    const Hit *selected() const {
        auto *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(list));
        if (!row)
            return nullptr;
        auto index = size_t(gtk_list_box_row_get_index(row));
        return index < hits.size() ? &hits[index] : nullptr;
    }
    void controls() {
        gtk_widget_set_sensitive(limit, !conversation.empty() || selected());
        gtk_widget_set_sensitive(more, !token && next && hits.size() < max_hits);
        gtk_widget_set_sensitive(open, !token && selected());
        gtk_widget_set_sensitive(clear, showing || reading);
        gtk_spinner_set_spinning(GTK_SPINNER(spinner), bool(token));
        visible(cancel, bool(token));
    }
    void focus_query() {
        gtk_widget_grab_focus(entry);
        gtk_editable_select_region(GTK_EDITABLE(entry), 0, -1);
    }
    search::Filters filters() const {
        auto value = [](GtkWidget *w) { return gtk_editable_get_text(GTK_EDITABLE(w)); };
        auto on = [](GtkWidget *w) -> bool { return gtk_check_button_get_active(GTK_CHECK_BUTTON(w)); };
        auto type = gtk_drop_down_get_selected(GTK_DROP_DOWN(kind));
        return {value(provider), value(project), static_cast<search::Filters::Kind>(type),
                on(attention),   on(running),    on(pinned)};
    }
    void changed_filters() {
        if (!gtk_widget_get_mapped(GTK_WIDGET(win)))
            return;
        reset();
        auto n = filters().count();
        auto caption = n ? "Filters (" + to_string(n) + ")" : "Filters";
        gtk_button_set_label(GTK_BUTTON(filter_toggle), caption.c_str());
    }
    void reset_filters() {
        for (auto *w : {provider, project})
            gtk_editable_set_text(GTK_EDITABLE(w), "");
        gtk_drop_down_set_selected(GTK_DROP_DOWN(kind), 0);
        for (auto *w : {attention, running, pinned})
            gtk_check_button_set_active(GTK_CHECK_BUTTON(w), false);
        focus_query();
    }
    void focus_filters() {
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(filter_toggle), true);
        gtk_widget_grab_focus(provider);
        gtk_editable_select_region(GTK_EDITABLE(provider), 0, -1);
    }
    void display(const string &body, const char *empty, bool loaded = false) {
        showing = loaded;
        auto *view = GTK_TEXT_VIEW(text);
        auto *b = gtk_text_view_get_buffer(view);
        gtk_text_buffer_set_text(b, body.c_str(), int(body.size()));
        visible(hint, body.empty());
        if (body.empty())
            return caption(hint, empty);
        GtkTextIter start;
        gtk_text_buffer_get_start_iter(b, &start);
        gtk_text_buffer_place_cursor(b, &start);
        gtk_text_view_scroll_to_mark(view, gtk_text_buffer_get_insert(b), 0, true, 0, 0);
    }
    void choose() {
        if (reading)
            stop();
        const auto *h = selected();
        visible(clipped, h && h->truncated);
        caption(title, h ? name(*h) : "Indexed text");
        string info;
        if (h) {
            info = source(*h) + "    ·    " + h->event_id + "    ·    " + h->revision;
            if (h->message_sequence)
                info += "    ·    Message " + to_string(*h->message_sequence);
        }
        caption(metadata, info);
        display("", h ? "Open text to read this indexed revision." : "No result selected");
        controls();
        if (h && !token)
            say("Press Enter on a result or Ctrl+O to read the selected revision.");
    }
    void reset() {
        stop();
        hits.clear();
        next.reset();
        gtk_list_box_remove_all(GTK_LIST_BOX(list));
        choose();
        caption(count, "Results");
        caption(coverage, "Searches the running local Workspace host. Provider history may be incomplete.");
        say("Press Enter to search. Use body:\"exact phrase\" to search text.");
    }
    void clear_text() {
        if (showing || reading)
            choose();
    }
    void toggle_scope() {
        if (conversation.empty()) {
            auto *h = selected();
            if (!h)
                return;
            conversation = h->conversation;
            caption(scope, "Only in    " + name(*h));
            gtk_widget_set_tooltip_text(scope, conversation.c_str());
        } else {
            conversation.clear();
            caption(scope, "All local conversations");
        }
        gtk_button_set_label(GTK_BUTTON(limit),
                             conversation.empty() ? "This conversation" : "All conversations");
        reset();
        focus_query();
    }

    // Every new request owns a distinct cancellation token. Neither a stale
    // document nor a late page may repopulate a changed query or selection.
    template <class T, class Work, class Done> void request(Work work, Done done, const char *message) {
        struct Result {
            T value;
            string error;
        };
        token = make_shared<atomic_bool>(false);
        controls();
        say(message);
        local::background<Result>(
            GTK_WIDGET(win),
            [job = token, work = std::move(work)] {
                try {
                    return Result{work(*job), {}};
                } catch (const exception &e) {
                    return Result{{}, e.what()};
                }
            },
            [this, job = token, done = std::move(done)](Result result) {
                if (*job || token != job)
                    return;
                stop();
                if (result.error.empty())
                    done(std::move(result.value));
                else
                    say(result.error, true);
                controls();
            });
    }
    void open_text() {
        const auto *h = selected();
        if (!h || token)
            return;
        display("", "Open text to read this indexed revision.");
        reading = true;
        request<search::Document>(
            [hit = *h](const atomic_bool &stop) { return search::read(hit, stop); },
            [this](search::Document d) {
                display(d.text, "This indexed document is empty.", true);
                say(d.truncated
                        ? "Truncated by the Workspace index. Only part of the source is available."
                        : "Read-only indexed text. Press Ctrl+D to focus it for selection and copying.");
            },
            "Checking the selected revision…");
    }
    void append(const Hit &h) {
        auto *item = pad(column(4), 7);
        auto *head = add(item, row(7));
        add(head, expand(label(name(h), "heading")));
        if (h.archived)
            add(head, label("Archived", "muted"));
        if (h.truncated)
            add(head, label("Truncated", "accent"));
        auto origin = line(h.provider.empty() ? h.kind : h.provider);
        add(item, label(origin + "   ·   " + source(h), "caption"));
        auto *snippet = GTK_LABEL(add(item, label(line(h.snippet))));
        gtk_label_set_wrap(snippet, true);
        gtk_label_set_wrap_mode(snippet, PANGO_WRAP_WORD_CHAR);
        gtk_label_set_lines(snippet, 2);
        auto tip = name(h) + "\n" + h.cwd + "\n" + h.snippet;
        gtk_widget_set_tooltip_text(item, tip.c_str());
        gtk_list_box_append(GTK_LIST_BOX(list), item);
    }
    void show_page(search::Page page) {
        next = page.next_before;
        const auto &c = page.coverage;
        caption(coverage,
                "Entire index    " + to_string(c.conversations) +
                    (c.conversations == 1 ? " conversation" : " conversations") + "   ·   " +
                    to_string(c.indexed_documents) + (c.indexed_documents == 1 ? " document" : " documents") +
                    "   ·   " + to_string(c.external_documents) + " external   ·   Pending   " +
                    to_string(c.pending_conversations) + " conversations, " + to_string(c.pending_messages) +
                    " messages" + (c.provider_history_complete ? "" : "   ·   Provider history incomplete"));
        auto before = hits.size();
        bool capped = false;
        for (auto &h : page.hits) {
            if (ranges::any_of(hits, [&](auto &old) { return h.same_anchor(old); }))
                continue;
            if (hits.size() == max_hits) {
                capped = true;
                break;
            }
            hits.push_back(std::move(h));
            append(hits.back());
        }
        capped |= hits.size() == max_hits && next.has_value();
        caption(count, to_string(hits.size()) + (hits.size() == 1 ? " result" : " results") +
                           (capped ? "   ·   Limit reached"
                            : next ? "   ·   More available"
                                   : ""));
        if (!before && !hits.empty()) {
            auto *box = GTK_LIST_BOX(list);
            gtk_list_box_select_row(box, gtk_list_box_get_row_at_index(box, 0));
        }
        if (capped)
            say("Showing the first 240 results. Narrow your search for more.");
        else if (before == hits.size() && next)
            say("No new matches on this page. Load more to continue searching.");
        else if (hits.empty())
            say("No matching indexed documents. Try a different query or scope.");
        else
            say("Press Enter on a result or Ctrl+O to open the selected revision.");
    }
    void run(bool append_page = false) {
        if (append_page && (token || !next || hits.size() >= max_hits))
            return;
        if (!append_page)
            reset();
        search::Query q;
        q.query = gtk_editable_get_text(GTK_EDITABLE(entry));
        auto p = q.query.c_str();
        while (*p && g_unichar_isspace(g_utf8_get_char(p)))
            p = g_utf8_next_char(p);
        if (!*p || q.query.size() > 4096)
            return say("Enter search terms of up to 4,096 UTF-8 bytes.", true);
        q.query = filters().qualify(std::move(q.query));
        if (q.query.size() > 4096)
            return say("Search terms and filters combined must fit in 4,096 UTF-8 bytes.", true);
        q.conversation = conversation;
        q.before = next;
        q.include_archived = gtk_check_button_get_active(GTK_CHECK_BUTTON(archive));
        request<search::Page>([q](const atomic_bool &stop) { return search::fetch(q, stop); },
                              [this](search::Page page) { show_page(std::move(page)); },
                              "Searching the local index…");
    }
    void interrupt() {
        if (!token)
            return;
        stop();
        controls();
        say("Cancelled. No new data loaded.");
    }
    bool key(guint value, GdkModifierType state) {
        auto mods = state & gtk_accelerator_get_default_mod_mask();
        auto key = gdk_keyval_to_lower(value);
        auto *focus = gtk_window_get_focus(win);
        if (!mods && key == GDK_KEY_F5)
            run();
        else if (mods == (GDK_CONTROL_MASK | GDK_SHIFT_MASK) && key == GDK_KEY_k)
            clear_text();
        else if (mods == (GDK_CONTROL_MASK | GDK_SHIFT_MASK) && key == GDK_KEY_f)
            focus_filters();
        else if (mods == (GDK_CONTROL_MASK | GDK_SHIFT_MASK) && key == GDK_KEY_r)
            reset_filters();
        else if (!mods && key == GDK_KEY_Down && !hits.empty() && focus &&
                 (focus == entry || gtk_widget_is_ancestor(focus, entry))) {
            auto *box = GTK_LIST_BOX(list);
            auto *first = gtk_list_box_get_row_at_index(box, 0);
            gtk_list_box_select_row(box, first);
            gtk_widget_grab_focus(GTK_WIDGET(first));
        } else if (mods != GDK_CONTROL_MASK)
            return false;
        else if (key == GDK_KEY_f)
            focus_query();
        else if (key == GDK_KEY_l)
            toggle_scope();
        else if (key == GDK_KEY_i)
            gtk_widget_activate(archive);
        else if (key == GDK_KEY_n)
            run(true);
        else if (key == GDK_KEY_o)
            open_text();
        else if (key == GDK_KEY_d)
            gtk_widget_grab_focus(text);
        else if (key == GDK_KEY_period)
            interrupt();
        else
            return false;
        return true;
    }

    void build_filters(GtkWidget *root, GtkWidget *bar) {
        filter_toggle = add(bar, gtk_toggle_button_new_with_label("Filters"));
        gtk_widget_set_tooltip_text(filter_toggle, "Filter by provider, project and status   Ctrl+Shift+F");
        filter_panel = add(root, column(8));
        visible(filter_panel, false);
        connect(filter_toggle, "toggled", [this] {
            visible(filter_panel, gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(filter_toggle)));
        });
        auto *values = add(filter_panel, row(10));
        auto field = [&](const char *hint) {
            auto *w = add(values, expand(gtk_entry_new()));
            gtk_entry_set_placeholder_text(GTK_ENTRY(w), hint);
            gtk_accessible_update_property(GTK_ACCESSIBLE(w), GTK_ACCESSIBLE_PROPERTY_LABEL, hint, -1);
            gtk_entry_set_max_length(GTK_ENTRY(w), 4097);
            gtk_editable_set_enable_undo(GTK_EDITABLE(w), false);
            connect(w, "activate", [this] { run(); });
            connect(w, "changed", [this] { changed_filters(); });
            return w;
        };
        provider = field("Provider");
        project = field("Project name or path");
        auto *options = add(filter_panel, row(12));
        const char *kinds[]{"All kinds", "API", "CLI", "Task", nullptr};
        kind = add(options, gtk_drop_down_new_from_strings(kinds));
        g_signal_connect(
            kind, "notify::selected",
            G_CALLBACK(+[](GtkDropDown *, GParamSpec *, Browser *self) { self->changed_filters(); }), this);
        attention = add(options, gtk_check_button_new_with_label("Needs attention"));
        running = add(options, gtk_check_button_new_with_label("Running"));
        pinned = add(options, gtk_check_button_new_with_label("Pinned"));
        for (auto *w : {attention, running, pinned})
            connect(w, "toggled", [this] { changed_filters(); });
        add(options, expand(label("")));
        add(options, button(
                         "Reset filters", [this] { reset_filters(); },
                         "Keep the query, conversation scope and archive option   Ctrl+Shift+R"));
    }
    void build(GtkWindow *parent) {
        auto *root = pad(column(10), 18);
        win = dialog(parent, "Workspace history", 1020, 660, root);
        auto *top = add(root, row(12));
        add(top, expand(label("Workspace history", "title")));
        add(top, label("LOCAL   ·   READ ONLY", "good"));
        add(top, icon("window-close-symbolic", "Close   Esc", [this] { gtk_window_destroy(win); }));

        auto *bar = add(root, row(10));
        entry = add(bar, expand(gtk_entry_new()));
        gtk_entry_set_max_length(GTK_ENTRY(entry), 4097);
        gtk_editable_set_enable_undo(GTK_EDITABLE(entry), false);
        gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "Search terms, body:\"exact phrase\" or provider:…");
        gtk_widget_set_tooltip_text(entry, "Search indexed text and conversation details   Ctrl+F");
        build_filters(root, bar);
        archive = add(bar, gtk_check_button_new_with_label("Include archived"));
        gtk_widget_set_tooltip_text(
            archive,
            "Toggle archived conversations   Ctrl+I\nAn explicit is:archived filter also includes them.");
        add(bar, styled(button("Search", [this] { run(); }, "Search   Enter or F5"), "suggested-action"));
        auto *filters = add(root, row());
        scope = add(filters, expand(label("All local conversations", "heading")));
        limit = add(filters, button(
                                 "This conversation", [this] { toggle_scope(); },
                                 "Switch between the selected conversation and all conversations   Ctrl+L"));

        auto *split = GTK_PANED(add(root, expand(gtk_paned_new(GTK_ORIENTATION_HORIZONTAL), true)));
        gtk_paned_set_resize_start_child(split, false);
        gtk_paned_set_position(split, 356);
        auto *left = pad(column(8), 4);
        gtk_paned_set_start_child(split, left);
        auto *results = add(left, row());
        count = add(results, expand(label("", "heading")));
        more = add(results, button("Load more", [this] { run(true); }, "Load the next page   Ctrl+N"));
        list = gtk_list_box_new();
        gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_BROWSE);
        gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(list), true);
        gtk_list_box_set_show_separators(GTK_LIST_BOX(list), true);
        add(left, scroll(list));

        auto *right = pad(column(8), 4);
        gtk_paned_set_end_child(split, right);
        auto *details = add(right, row());
        title = add(details, expand(label("", "heading")));
        clipped = add(details, label("Truncated", "accent"));
        gtk_widget_set_tooltip_text(clipped, "Only part of the original source was indexed.");
        clear = add(details, button(
                                 "Clear text", [this] { clear_text(); },
                                 "Clear the open text and keep the results   Ctrl+Shift+K"));
        open =
            add(details, button("Open text", [this] { open_text(); }, "Read this indexed revision   Ctrl+O"));
        metadata = add(right, label("", "muted"));
        text = gtk_text_view_new();
        auto *v = GTK_TEXT_VIEW(text);
        gtk_text_view_set_editable(v, false);
        gtk_text_view_set_cursor_visible(v, false);
        gtk_text_view_set_wrap_mode(v, GTK_WRAP_WORD_CHAR);
        gtk_text_view_set_left_margin(v, 14);
        gtk_text_view_set_right_margin(v, 14);
        gtk_text_view_set_top_margin(v, 12);
        gtk_text_view_set_bottom_margin(v, 12);
        gtk_text_view_set_pixels_below_lines(v, 2);
        gtk_text_buffer_set_enable_undo(gtk_text_view_get_buffer(v), false);
        gtk_accessible_update_property(GTK_ACCESSIBLE(text), GTK_ACCESSIBLE_PROPERTY_LABEL, "Indexed text",
                                       -1);
        auto *overlay = GTK_OVERLAY(add(right, expand(gtk_overlay_new(), true)));
        auto *frame = scroll(text);
        gtk_scrolled_window_set_has_frame(GTK_SCROLLED_WINDOW(frame), true);
        gtk_overlay_set_child(overlay, frame);
        hint = label("", "muted");
        gtk_widget_set_halign(hint, GTK_ALIGN_CENTER);
        gtk_widget_set_valign(hint, GTK_ALIGN_CENTER);
        gtk_widget_set_can_target(hint, false);
        gtk_overlay_add_overlay(overlay, hint);

        coverage = add(root, label("", "muted"));
        auto *footer = add(root, styled(row(), "footer"));
        spinner = add(footer, gtk_spinner_new());
        status = add(footer, expand(label("", "muted")));
        cancel =
            add(footer, button("Cancel", [this] { interrupt(); }, "Cancel the pending request   Ctrl+."));
        connect(entry, "changed", [this] { reset(); });
        connect(entry, "activate", [this] { run(); });
        connect(archive, "toggled", [this] {
            reset();
            focus_query();
        });
        // Disposing the list clears its selection after the toolbar has
        // already gone. Do not try to update controls during teardown.
        connect(list, "selected-rows-changed", [this] {
            if (gtk_widget_get_mapped(GTK_WIDGET(win)))
                choose();
        });
        g_signal_connect(list, "row-activated",
                         G_CALLBACK(+[](GtkListBox *box, GtkListBoxRow *row, Browser *self) {
                             gtk_list_box_select_row(box, row);
                             self->open_text();
                         }),
                         this);
        auto *keys = gtk_event_controller_key_new();
        gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
        g_signal_connect(keys, "key-pressed",
                         G_CALLBACK(+[](GtkEventControllerKey *, guint key, guint, GdkModifierType state,
                                        Browser *self) -> gboolean { return self->key(key, state); }),
                         this);
        gtk_widget_add_controller(GTK_WIDGET(win), keys);
        connect(GTK_WIDGET(win), "unmap", [this] { stop(); });
        g_object_set_data_full(G_OBJECT(win), "temper-workspace-search", this,
                               [](gpointer p) { delete static_cast<Browser *>(p); });
        reset();
        gtk_window_present(win);
        focus_query();
    }
};
} // namespace

void show_search(GtkWindow *parent) {
    if (parent)
        (new Browser)->build(parent);
}
} // namespace temper::workspace
