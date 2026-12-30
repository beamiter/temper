#include "search_preview.hpp"
#include "window.hpp"

#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>

namespace temper {
namespace {
using namespace ui;

struct Find {
    std::weak_ptr<Terminal> source;
    GtkWidget *entry{}, *sensitive{}, *wrap{}, *message{}, *badge{};
    guint timeout = 0;
    std::string count;
    SearchPreview snapshot;
    GtkWidget *preview{}, *preview_box{}, *location{};
    GtkTextView *view{};
    GtkTextTag *highlight{};
    GtkTextMark *mark{};
    std::size_t current = 0;
    std::size_t shown = std::string::npos;
    bool native_search = false;

    explicit Find(const std::vector<Block> &blocks) : snapshot(blocks) {}

    bool previewing() const { return gtk_check_button_get_active(GTK_CHECK_BUTTON(preview)); }
    void clear_preview() {
        shown = std::string::npos;
        current = 0;
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(view), "", 0);
        gtk_label_set_text(GTK_LABEL(location), "");
    }
    void paint() {
        const auto &hits = snapshot.hits();
        const auto &hit = hits[current];
        const auto &document = snapshot.documents()[hit.document];
        auto *buffer = gtk_text_view_get_buffer(view);
        if (shown != hit.document) {
            gtk_text_buffer_set_text(buffer, document.text.data(), document.text.size());
            shown = hit.document;
        }
        GtkTextIter first, last;
        gtk_text_buffer_get_bounds(buffer, &first, &last);
        gtk_text_buffer_remove_tag(buffer, highlight, &first, &last);
        gtk_text_buffer_get_iter_at_offset(buffer, &first, hit.begin);
        gtk_text_buffer_get_iter_at_offset(buffer, &last, hit.end);
        gtk_text_buffer_apply_tag(buffer, highlight, &first, &last);
        gtk_text_buffer_move_mark(buffer, mark, &first);
        gtk_text_view_scroll_to_mark(view, mark, 0.1, false, 0, 0);
        auto description = "Record #" + std::to_string(document.id) +
                           (document.output ? "   ·   Output" : "   ·   Command") +
                           (document.truncated ? " (truncated)" : "") + "   ·   Line " +
                           std::to_string(gtk_text_iter_get_line(&first) + 1) + "   ·   Frozen snapshot";
        if (snapshot.missing())
            description += "   ·   " + std::to_string(snapshot.missing()) + " outputs unavailable";
        gtk_label_set_text(GTK_LABEL(location), description.c_str());
        report("Preview: " + std::to_string(current + 1) + " of " + std::to_string(hits.size()));
    }

    ~Find() {
        if (timeout)
            g_source_remove(timeout);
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
        if (timeout) {
            g_source_remove(timeout);
            timeout = 0;
        }
        auto terminal = source.lock();
        if (!terminal)
            return report("The source pane closed");
        std::string input = gtk_editable_get_text(GTK_EDITABLE(entry));
        bool regex = input.size() >= 2 && input.front() == '/' && input.back() == '/';
        visible(badge, regex);
        bool exact = gtk_check_button_get_active(GTK_CHECK_BUTTON(sensitive));
        if (previewing()) {
            clear_preview();
            auto reason = snapshot.find(regex ? input.substr(1, input.size() - 2) : input, regex, exact);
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
        if (timeout) {
            prepare();
            if (!previous)
                return;
        }
        auto terminal = source.lock();
        if (!terminal)
            return report("The source pane closed");
        bool loop = gtk_check_button_get_active(GTK_CHECK_BUTTON(wrap));
        if (previewing()) {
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
    auto *body = pad(column(10), 14);
    auto *d = dialog(win, "Find in terminal", 520, -1, body);
    auto *state = new Find(active()->blocks);
    state->source = active()->term;
    g_object_set_data_full(G_OBJECT(d), "temper-find", state,
                           [](gpointer data) { delete static_cast<Find *>(data); });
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
    visible(state->preview_box, false);
    connect(state->preview, "toggled", [state, d] {
        visible(state->preview_box, state->previewing());
        gtk_window_set_default_size(d, 520, state->previewing() ? 380 : -1);
        state->prepare();
        gtk_widget_grab_focus(state->entry);
        gtk_editable_set_position(GTK_EDITABLE(state->entry), -1);
    });
    connect(e, "changed", [state] { state->changed(); });
    connect(e, "activate", [state] { state->step(false); });
    connect(state->sensitive, "toggled", [state] { state->prepare(); });
    auto *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed",
                     G_CALLBACK(+[](GtkEventControllerKey *, guint key, guint, GdkModifierType mods,
                                    Find *state) -> gboolean {
                         bool previous = mods & GDK_SHIFT_MASK;
                         if (key == GDK_KEY_F3 ||
                             (previous && (key == GDK_KEY_Return || key == GDK_KEY_KP_Enter))) {
                             state->step(previous);
                             return true;
                         }
                         return false;
                     }),
                     state);
    gtk_widget_add_controller(GTK_WIDGET(d), keys);
    gtk_window_present(d);
    gtk_widget_grab_focus(e);
}
} // namespace temper
