#include "block_menu.hpp"
#include "card_hit.hpp"
#include "search_preview.hpp"
#include "window.hpp"

#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>

namespace temper {
namespace {
using namespace ui;
using Slice = SearchPreview::Slice;

struct Find : std::enable_shared_from_this<Find> {
    std::weak_ptr<Terminal> source;
    std::function<bool()> available;
    GtkWidget *entry{}, *sensitive{}, *wrap{}, *message{}, *badge{};
    guint timeout = 0;
    std::string count;
    SearchPreview snapshot;
    GtkWidget *preview{}, *preview_box{}, *location{};
    GtkWidget *scope{}, *first{}, *newest{}, *jump{}, *pin{};
    Pane *origin{}; // Borrowed only while available() verifies the original pane and terminal.
    std::function<void(int, const SearchPreview::Document &, const SearchPreview::Hit &)> visit;
    std::function<bool(int)> bookmark;
    GtkWidget *actions{}, *context_button{}, *copy_context{}, *hint{};
    GtkTextView *view{};
    GtkTextTag *highlight{};
    GtkTextMark *mark{};
    std::size_t current = 0;
    std::size_t shown = std::string::npos;
    bool native_search = false, context = false, closed = false, private_tab = false;
    bool copy_key{}, all_key{}, context_key{}, excerpt_key{};
    bool jump_key{}, pin_key{}, first_key{}, newest_key{};

    explicit Find(const std::vector<Block> &blocks) : snapshot(blocks) {}
    ~Find() {
        if (!closed)
            close();
    }

    bool previewing() const { return gtk_check_button_get_active(GTK_CHECK_BUTTON(preview)); }
    void advise(const std::string &text) {
        gtk_label_set_text(GTK_LABEL(hint), text.c_str());
        gtk_widget_set_tooltip_text(hint, text.c_str());
    }
    void set_context(bool enabled) {
        context = enabled;
        visible(copy_context, enabled);
        gtk_button_set_label(GTK_BUTTON(context_button), enabled ? "Back" : "Context");
        shown = std::string::npos;
    }
    void controls(int index = -1) {
        bool pinned = index >= 0 && origin->blocks[index].pinned;
        bool allowed = index >= 0 && !private_tab && !origin->blocks[index].private_record;
        gtk_widget_set_sensitive(jump, index >= 0);
        gtk_widget_set_sensitive(pin, allowed);
        gtk_button_set_label(GTK_BUTTON(pin), pinned ? "Unpin" : "Pin");
    }
    void clear_preview() {
        controls();
        set_context(false);
        gtk_widget_set_sensitive(actions, false);
        advise("");
        current = 0;
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(view), "", 0);
        gtk_label_set_text(GTK_LABEL(location), "");
    }
    void paint() {
        const auto &hits = snapshot.hits();
        const auto &hit = hits[current];
        const auto &document = snapshot.documents()[hit.document];
        auto *buffer = gtk_text_view_get_buffer(view);
        SearchPreview::Excerpt excerpt;
        if (context) {
            excerpt = snapshot.extract(current, Slice::context);
            if (!excerpt.error.empty())
                set_context(false);
        }
        if (context)
            gtk_text_buffer_set_text(buffer, excerpt.text.c_str(), -1);
        else if (shown != hit.document)
            gtk_text_buffer_set_text(buffer, document.text.data(), document.text.size());
        shown = hit.document;
        GtkTextIter first, last;
        gtk_text_buffer_get_bounds(buffer, &first, &last);
        gtk_text_buffer_remove_tag(buffer, highlight, &first, &last);
        if (context) {
            gtk_text_buffer_get_iter_at_line(buffer, &first, excerpt.before);
            last = first;
            gtk_text_iter_forward_to_line_end(&last);
        } else {
            gtk_text_buffer_get_iter_at_offset(buffer, &first, hit.begin);
            gtk_text_buffer_get_iter_at_offset(buffer, &last, hit.end);
        }
        gtk_text_buffer_apply_tag(buffer, highlight, &first, &last);
        gtk_text_buffer_move_mark(buffer, mark, &first);
        gtk_text_view_scroll_to_mark(view, mark, 0.1, false, 0, 0);
        auto description = "Record #" + std::to_string(document.id) +
                           (document.output ? "   ·   Output" : "   ·   Command") +
                           (document.truncated ? " (truncated)" : "") + "   ·   Line " +
                           std::to_string(hit.line + 1) +
                           (context ? "   ·   Context" : "   ·   Frozen snapshot");
        if (snapshot.missing())
            description += "   ·   " + std::to_string(snapshot.missing()) + " outputs unavailable";
        gtk_label_set_text(GTK_LABEL(location), description.c_str());
        gtk_widget_set_tooltip_text(location, description.c_str());
        gtk_widget_set_sensitive(actions, true);
        int index = available() ? snapshot.resolve(current, origin->blocks) : -1;
        controls(index);
        if (index < 0)
            advise("The record changed or expired. Only the frozen text remains.");
        else if (!excerpt.error.empty())
            advise(excerpt.error);
        else if (private_tab || document.private_record)
            advise("Clipboard actions are disabled for private records.");
        else if (excerpt.omitted)
            advise("Incomplete edge lines omitted. Text is unredacted.");
        else
            advise(context ? "Unredacted context · Esc to return"
                           : "Unredacted text · Copy up to 500 retained lines and 64 KiB");
        report("Preview: " + std::to_string(current + 1) + " of " + std::to_string(hits.size()));
    }

    bool ready() {
        if (closed || !previewing() || timeout || shown == std::string::npos)
            return false;
        if (!available()) {
            clear_preview();
            advise("The original pane is no longer available.");
            return false;
        }
        return true;
    }
    void activate(bool toggle) {
        if (!ready())
            return;
        int index = snapshot.resolve(current, origin->blocks);
        if (index < 0) {
            controls();
            return advise("The record changed or expired. Reopen Find to search again.");
        }
        if (toggle) {
            if (private_tab || origin->blocks[index].private_record)
                return advise("Pinning is disabled for private records in Find.");
            bool pinned = bookmark(index);
            controls(index);
            return advise(pinned ? "Command pinned" : "Command unpinned");
        }
        const auto &hit = snapshot.hits()[current];
        // Closing Find may release its last widget-owned reference.
        auto hold = shared_from_this();
        visit(index, snapshot.documents()[hit.document], hit);
    }
    void toggle_context() {
        if (ready()) {
            set_context(!context);
            paint();
        }
    }
    void copy_lines(Slice slice) {
        if (!ready() || private_tab || (slice == Slice::context && !context))
            return;
        if (snapshot.documents()[shown].private_record)
            return advise("Clipboard actions are disabled for private records.");
        auto part = snapshot.extract(current, slice);
        if (!part.error.empty())
            return advise(part.error);
        copy(hint, part.text);
        advise("Copied " + std::to_string(part.lines) +
               (part.lines == 1 ? " retained line" : " retained lines") + " · Unredacted");
    }
    bool action_key(guint key, GdkModifierType mods) {
        if (closed || !previewing())
            return false;
        key = gdk_keyval_to_lower(key);
        auto mask = mods & gtk_accelerator_get_default_mod_mask();
        if (mask == GDK_ALT_MASK && key == GDK_KEY_j && jump_key)
            activate(false);
        else if (mask == (GDK_CONTROL_MASK | GDK_SHIFT_MASK) && key == GDK_KEY_b && pin_key)
            activate(true);
        else if (mask == GDK_ALT_MASK &&
                 ((key == GDK_KEY_i && first_key) || (key == GDK_KEY_n && newest_key))) {
            auto *check = GTK_CHECK_BUTTON(key == GDK_KEY_i ? first : newest);
            gtk_check_button_set_active(check, !gtk_check_button_get_active(check));
        } else if ((!mask && key == GDK_KEY_Escape && context) ||
                   (mask == GDK_ALT_MASK && key == GDK_KEY_k && context_key))
            toggle_context();
        else if (mask == GDK_ALT_MASK && key == GDK_KEY_m && all_key)
            copy_lines(Slice::matches);
        else if (mask == GDK_ALT_MASK && key == GDK_KEY_c && excerpt_key && context)
            copy_lines(Slice::context);
        else if (mask == (GDK_CONTROL_MASK | GDK_SHIFT_MASK) && key == GDK_KEY_c && copy_key) {
            int start, end;
            if (gtk_editable_get_selection_bounds(GTK_EDITABLE(entry), &start, &end)) {
                if (!private_tab && available())
                    copy(entry, take(gtk_editable_get_chars(GTK_EDITABLE(entry), start, end)));
            } else
                copy_lines(context ? Slice::context : Slice::line);
        } else
            return false;
        return true;
    }
    void close() {
        closed = true;
        if (timeout)
            g_source_remove(timeout);
        timeout = 0;
        if (native_search) {
            if (auto terminal = source.lock())
                vte_terminal_search_set_regex(terminal->vte, nullptr, 0);
        }
    }

    void report(const std::string &text) {
        gtk_label_set_text(GTK_LABEL(message), text.c_str());
        gtk_widget_set_tooltip_text(message, text.c_str());
    }

    void changed() {
        if (closed)
            return;
        if (previewing()) {
            clear_preview();
            report("Searching…");
        }
        if (timeout)
            g_source_remove(timeout);
        timeout = g_timeout_add(
            120,
            [](gpointer data) -> gboolean {
                auto *self = static_cast<Find *>(data);
                self->timeout = 0;
                self->prepare();
                return G_SOURCE_REMOVE;
            },
            this);
    }

    void prepare() {
        if (closed)
            return;
        if (timeout) {
            g_source_remove(timeout);
            timeout = 0;
        }
        auto terminal = source.lock();
        if (!terminal || !available()) {
            clear_preview();
            return report("The source pane is unavailable");
        }
        std::string input = gtk_editable_get_text(GTK_EDITABLE(entry));
        bool regex = input.size() >= 2 && input.front() == '/' && input.back() == '/';
        visible(badge, regex);
        bool exact = gtk_check_button_get_active(GTK_CHECK_BUTTON(sensitive));
        if (previewing()) {
            clear_preview();
            auto filter = SearchPreview::Scope(gtk_drop_down_get_selected(GTK_DROP_DOWN(scope)));
            auto reason = snapshot.find(regex ? input.substr(1, input.size() - 2) : input, regex, exact,
                                        filter, gtk_check_button_get_active(GTK_CHECK_BUTTON(first)),
                                        gtk_check_button_get_active(GTK_CHECK_BUTTON(newest)));
            if (!reason.empty())
                return report(reason);
            return paint();
        }
        auto *vte = terminal->vte;
        native_search = true;
        vte_terminal_search_set_regex(vte, nullptr, 0);
        if (vte_terminal_get_has_selection(vte) && !input.empty())
            vte_terminal_unselect_all(vte);
        if (input.empty())
            return report("Enter text or /pattern/");
        if (input == "//")
            return report("Empty regular expression");
        auto pattern =
            regex ? input.substr(1, input.size() - 2) : take(g_regex_escape_string(input.c_str(), -1));
        if (regex)
            pattern.insert(0, "(*LIMIT_MATCH=50000)(*LIMIT_DEPTH=256)");
        GError *error = nullptr;
        auto flags = VTE_REGEX_FLAGS_DEFAULT | PCRE2_MULTILINE | (exact ? 0 : PCRE2_CASELESS);
        auto *expression = vte_regex_new_for_search(pattern.c_str(), -1, flags, &error);
        if (!expression) {
            report(error ? error->message : "Invalid regular expression");
            g_clear_error(&error);
            return;
        }
        vte_terminal_search_set_regex(vte, expression, 0);
        vte_regex_unref(expression);

        // VTE exposes directional search, but no count. Provide an explicitly
        // approximate tally over a bounded UTF-8 snapshot, never the clipboard.
        auto snapshot = terminal->text();
        if (snapshot.size() > 512 * 1024) {
            auto *begin = snapshot.data() + snapshot.size() - 512 * 1024;
            while ((*begin & 0xc0) == 0x80)
                ++begin;
            snapshot.erase(0, begin - snapshot.data());
        }
        auto *re = g_regex_new(pattern.c_str(),
                               GRegexCompileFlags(G_REGEX_MULTILINE | (exact ? 0 : G_REGEX_CASELESS)),
                               G_REGEX_MATCH_NOTEMPTY, nullptr);
        count = "Count unavailable";
        if (re) {
            GMatchInfo *matches = nullptr;
            g_regex_match(re, snapshot.c_str(), G_REGEX_MATCH_NOTEMPTY, &matches);
            int n = 0;
            auto deadline = g_get_monotonic_time() + 20000;
            while (matches && g_match_info_matches(matches) && n < 10000) {
                ++n;
                if (g_get_monotonic_time() >= deadline || !g_match_info_next(matches, nullptr))
                    break;
            }
            if (matches)
                g_match_info_free(matches);
            g_regex_unref(re);
            count = std::to_string(n) + "+ matches in snapshot";
        }
        step(false);
    }

    void step(bool previous) {
        if (closed)
            return;
        if (timeout) {
            prepare();
            if (!previous)
                return;
        }
        auto terminal = source.lock();
        if (!terminal || !available()) {
            clear_preview();
            return report("The source pane is unavailable");
        }
        bool loop = gtk_check_button_get_active(GTK_CHECK_BUTTON(wrap));
        if (previewing()) {
            if (!ready())
                return;
            auto n = snapshot.hits().size();
            if (n == 0)
                return;
            if (!loop && (previous ? current == 0 : current + 1 == n))
                return report("No further matches");
            current = (current + (previous ? n - 1 : 1)) % n;
            return paint();
        }
        auto *vte = terminal->vte;
        if (!vte_terminal_search_get_regex(vte))
            return;
        vte_terminal_search_set_wrap_around(vte, loop);
        bool found = previous ? vte_terminal_search_find_previous(vte) : vte_terminal_search_find_next(vte);
        report(found ? count : loop ? "No matches" : "No further matches");
    }
};
} // namespace

void Window::search() {
    using namespace ui;
    auto *pane = active();
    if (!has(pane))
        return;
    auto *body = pad(column(10), 14);
    auto *d = dialog(win, "Find in terminal", 520, -1, body);
    auto state = std::make_shared<Find>(pane->blocks);
    state->source = pane->term;
    state->private_tab = pane->tab->privacy;
    state->available = [this, pane, weak = state->source, privacy = state->private_tab] {
        auto owner = weak.lock();
        return owner && has(pane) && active() == pane && pane->term == owner && pane->tab->privacy == privacy;
    };
    state->origin = pane;
    state->bookmark = [this, pane](int index) { return toggle_pin(pane, index); };
    state->visit = [this, pane, d, find = state.get()](int index, const SearchPreview::Document &document,
                                                       const SearchPreview::Hit &hit) {
        GtkWidget *card = nullptr;
        long row = -1;
        if (pane->mode == "chat" || pane->mode == "block") {
            card = gtk_widget_get_first_child(pane->list);
            for (int i = 0; card && i < index; ++i)
                card = gtk_widget_get_next_sibling(card);
            if (!card || !gtk_widget_get_mapped(card))
                return find->advise("This card is not visible. The preview is still available.");
        } else {
            // Reflow or eviction may have reassigned this row to another command.
            if (size_t(index) < pane->rows.size() && pane->rows[index] > 0) {
                auto start = pane->rows[index];
                if (document.output && hit.line <= size_t(G_MAXLONG - start) &&
                    block_menu::verified_row(pane, start + long(hit.line)) == index)
                    row = start + long(hit.line);
                else if (block_menu::verified_row(pane, start - 1) == index)
                    row = start - 1;
            }
            if (row < 0)
                return find->advise("No verified terminal position. The preview is still available.");
        }
        navigate(pane, index, true);
        if (card) {
            if (document.output && !mark_card_hit(card, pane->blocks[index], document, hit))
                notify("Jumped to the command. The match is outside the visible output.");
        } else {
            auto *offset = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(pane->term->vte));
            gtk_adjustment_set_value(offset, row);
        }
        gtk_window_close(d);
    };
    // The Copy command has its own lambda. Compare with the effective binding
    // so assigning Ctrl+Shift+C to another command also releases it here.
    auto binding = shortcuts.find({GDK_KEY_c, GDK_CONTROL_MASK | GDK_SHIFT_MASK});
    if (binding != shortcuts.end())
        for (const auto &command : commands)
            if (command.id == "copy")
                state->copy_key = binding->second.target_type() == command.run.target_type();
    binding = shortcuts.find({GDK_KEY_b, GDK_CONTROL_MASK | GDK_SHIFT_MASK});
    if (binding != shortcuts.end())
        for (const auto &command : commands)
            if ((command.id == "toggle_block_pinned" || command.id == "toggle_current_command_bookmark") &&
                binding->second.target_type() == command.run.target_type())
                state->pin_key = true;
    state->jump_key = !shortcuts.contains({GDK_KEY_j, GDK_ALT_MASK});
    state->first_key = !shortcuts.contains({GDK_KEY_i, GDK_ALT_MASK});
    state->newest_key = !shortcuts.contains({GDK_KEY_n, GDK_ALT_MASK});
    state->all_key = !shortcuts.contains({GDK_KEY_m, GDK_ALT_MASK});
    state->context_key = !shortcuts.contains({GDK_KEY_k, GDK_ALT_MASK});
    state->excerpt_key = !shortcuts.contains({GDK_KEY_c, GDK_ALT_MASK});
    connect(GTK_WIDGET(d), "unrealize", [state] { state->close(); });
    auto *line = add(body, row());
    auto *e = state->entry = add(line, expand(gtk_entry_new()));
    gtk_entry_set_placeholder_text(GTK_ENTRY(e), "Find text or /pattern/");
    gtk_entry_set_max_length(GTK_ENTRY(e), 1024);
    gtk_entry_set_icon_from_icon_name(GTK_ENTRY(e), GTK_ENTRY_ICON_PRIMARY, "edit-find-symbolic");
    add(line, icon("go-up-symbolic", "Previous · Shift+Enter", [state] { state->step(true); }));
    add(line, icon("go-down-symbolic", "Next · Enter", [state] { state->step(false); }));
    auto *controls = add(body, row(14));
    state->sensitive = add(controls, gtk_check_button_new_with_label("Aa"));
    gtk_widget_set_tooltip_text(state->sensitive, "Match case");
    state->wrap = add(controls, gtk_check_button_new_with_label("Wrap"));
    gtk_check_button_set_active(GTK_CHECK_BUTTON(state->wrap), true);
    state->preview = add(controls, gtk_check_button_new_with_label("Preview"));
    gtk_widget_set_tooltip_text(state->preview, "Navigate a frozen copy of completed commands and output");
    state->badge = add(controls, label("Regex", "accent"));
    visible(state->badge, false);
    state->message = add(controls, expand(label("Enter text or /pattern/", "caption")));
    state->preview_box = add(body, column());
    auto *filters = add(state->preview_box, row(10));
    const char *scopes[] = {"All text", "Commands", "Output", nullptr};
    state->scope = add(filters, gtk_drop_down_new_from_strings(scopes));
    gtk_widget_set_tooltip_text(state->scope, "Search commands, output or both");
    state->first = add(filters, gtk_check_button_new_with_label("One per block"));
    gtk_widget_set_tooltip_text(state->first,
                                state->first_key ? "First match per block · Alt+I" : "First match per block");
    state->newest = add(filters, gtk_check_button_new_with_label("Newest first"));
    gtk_widget_set_tooltip_text(state->newest,
                                state->newest_key ? "Newest blocks first · Alt+N" : "Newest blocks first");
    add(filters, expand(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0)));
    state->pin = add(filters, button(
                                  "Pin", [state] { state->activate(true); },
                                  state->pin_key ? "Toggle bookmark · Ctrl+Shift+B" : "Toggle bookmark"));
    state->jump = add(filters, button(
                                   "Jump", [state] { state->activate(false); },
                                   state->jump_key ? "Jump to record · Alt+J" : "Jump to record"));
    g_signal_connect(state->scope, "notify::selected",
                     G_CALLBACK(+[](GObject *, GParamSpec *, Find *state) { state->prepare(); }),
                     state.get());
    for (auto *option : {state->first, state->newest})
        connect(option, "toggled", [state] { state->prepare(); });
    state->location = add(state->preview_box, label("", "caption"));
    state->view = GTK_TEXT_VIEW(gtk_text_view_new());
    gtk_text_view_set_editable(state->view, false);
    gtk_text_view_set_cursor_visible(state->view, false);
    gtk_text_view_set_monospace(state->view, true);
    gtk_text_view_set_wrap_mode(state->view, GTK_WRAP_CHAR);
    gtk_widget_set_can_target(GTK_WIDGET(state->view), false);
    gtk_widget_set_focusable(GTK_WIDGET(state->view), false);
    auto *buffer = gtk_text_view_get_buffer(state->view);
    state->highlight = gtk_text_buffer_create_tag(buffer, "current", "background", "#fbb568", "foreground",
                                                  "#131a24", nullptr);
    GtkTextIter start;
    gtk_text_buffer_get_start_iter(buffer, &start);
    state->mark = gtk_text_buffer_create_mark(buffer, nullptr, &start, true);
    auto *area = add(state->preview_box, scroll(GTK_WIDGET(state->view)));
    gtk_widget_set_size_request(area, -1, 220);
    auto *actions = state->actions = add(state->preview_box, row());
    auto *one = add(actions, button(
                                 "Copy match", [state] { state->copy_lines(Slice::line); },
                                 state->copy_key ? "Copy this line · Ctrl+Shift+C" : "Copy this line"));
    auto *all = add(actions, button(
                                 "Copy matches", [state] { state->copy_lines(Slice::matches); },
                                 state->all_key ? "Copy each matching line once · Alt+M"
                                                : "Copy each matching line once"));
    state->context_button =
        add(actions, button(
                         "Context", [state] { state->toggle_context(); },
                         state->context_key ? "Show nearby lines · Alt+K" : "Show nearby lines"));
    state->copy_context =
        add(actions, button(
                         "Copy context", [state] { state->copy_lines(Slice::context); },
                         state->excerpt_key ? "Copy displayed lines · Alt+C" : "Copy displayed lines"));
    for (auto *item : {one, all, state->copy_context})
        gtk_widget_set_sensitive(item, !state->private_tab);
    state->hint = add(state->preview_box, label("", "caption"));
    state->clear_preview();
    visible(state->preview_box, false);
    connect(state->preview, "toggled", [state, d] {
        if (state->closed)
            return;
        visible(state->preview_box, state->previewing());
        gtk_window_set_default_size(d, 520, state->previewing() ? 500 : -1);
        state->prepare();
        // Auto-selecting the query can take ownership of the terminal's
        // primary selection. Leave any deliberate query selection intact.
        gtk_entry_grab_focus_without_selecting(GTK_ENTRY(state->entry));
    });
    connect(e, "changed", [state] { state->changed(); });
    connect(e, "activate", [state] { state->step(false); });
    connect(state->sensitive, "toggled", [state] { state->prepare(); });
    auto *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed",
                     G_CALLBACK(+[](GtkEventControllerKey *, guint key, guint, GdkModifierType mods,
                                    Find *state) -> gboolean {
                         if (state->action_key(key, mods))
                             return true;
                         bool previous = mods & GDK_SHIFT_MASK;
                         if (key == GDK_KEY_F3 ||
                             (previous && (key == GDK_KEY_Return || key == GDK_KEY_KP_Enter))) {
                             state->step(previous);
                             return true;
                         }
                         return false;
                     }),
                     state.get());
    gtk_widget_add_controller(GTK_WIDGET(d), keys);
    gtk_window_present(d);
    gtk_widget_grab_focus(e);
}
} // namespace temper
