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

    ~Find() {
        if (timeout)
            g_source_remove(timeout);
        if (auto terminal = source.lock())
            vte_terminal_search_set_regex(terminal->vte, nullptr, 0);
    }

    void report(const std::string &text) {
        gtk_label_set_text(GTK_LABEL(message), text.c_str());
        gtk_widget_set_tooltip_text(message, text.c_str());
    }

    void changed() {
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
        auto *vte = terminal->vte;
        vte_terminal_search_set_regex(vte, nullptr, 0);
        if (vte_terminal_get_has_selection(vte))
            vte_terminal_unselect_all(vte);
        std::string input = gtk_editable_get_text(GTK_EDITABLE(entry));
        bool regex = input.size() >= 2 && input.front() == '/' && input.back() == '/';
        visible(badge, regex);
        if (input.empty())
            return report("Enter text or /pattern/");
        if (input == "//")
            return report("Empty regular expression");
        bool exact = gtk_check_button_get_active(GTK_CHECK_BUTTON(sensitive));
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
        auto *vte = terminal->vte;
        if (!vte_terminal_search_get_regex(vte))
            return;
        bool loop = gtk_check_button_get_active(GTK_CHECK_BUTTON(wrap));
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
    auto *state = new Find;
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
    state->badge = add(controls, label("Regex", "accent"));
    visible(state->badge, false);
    state->message = add(controls, expand(label("Enter text or /pattern/", "caption")));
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
