#include "prompt_paste.hpp"
#include "clipboard_text.hpp"
#include "ui.hpp"
#include <optional>
#include <string_view>

namespace temper {
namespace {
using namespace std;
constexpr auto key = "temper-prompt-read";

// GTK VTE does not expose a bracketed-paste property. An empty paste
// synchronously emits either no bytes or a single empty bracketed frame.
// Observe the actual encoder immediately before sending a multiline draft.
bool bracketed(VteTerminal *term) {
    gboolean framed = false;
    auto id = g_signal_connect(term, "commit",
                               G_CALLBACK(+[](VteTerminal *, const char *text, guint n, gboolean *result) {
                                   *result = string_view(text, n) == "\033[200~\033[201~";
                               }),
                               &framed);
    vte_terminal_paste_text(term, "");
    g_signal_handler_disconnect(term, id);
    return framed;
}

struct Pending {
    GtkWindow *window;
    weak_ptr<Terminal> source;
    unsigned sequence;
    function<bool()> same_pane;
    function<void(string)> notice;
    GCancellable *io = g_cancellable_new();
    bool enter = false;
    ~Pending() {
        g_cancellable_cancel(io);
        g_object_unref(io);
    }

    shared_ptr<Terminal> target() const {
        auto t = source.lock();
        if (!t || !gtk_window_is_active(window) || gtk_window_get_focus(window) != t->widget() ||
            !gtk_widget_get_mapped(t->widget()) || !vte_terminal_get_input_enabled(t->vte) || !same_pane() ||
            !t->alive() || t->last_sequence() != sequence || t->busy())
            return {};
        return t;
    }
};

using Slot = shared_ptr<Pending>;
Slot *slot(GtkWindow *window) {
    return static_cast<Slot *>(g_object_get_data(G_OBJECT(window), key));
}
void refocus(GtkWindow *window, GParamSpec *, gpointer) {
    auto *active = slot(window);
    if (active && *active && !(*active)->target())
        active->reset();
}

void ready(const weak_ptr<Pending> &weak, optional<string> raw) {
    auto p = weak.lock();
    if (!p)
        return;
    auto *active = slot(p->window);
    if (!active || *active != p)
        return;
    active->reset();
    auto t = p->target();
    if (!t)
        return;
    if (!raw || raw->empty())
        return p->notice("Clipboard unavailable, empty or too large. Pending input cancelled.");
    auto text = clipboard_draft(*raw);
    if (!text)
        return p->notice("Paste cancelled. Clipboard contains unsupported control characters.");

    // Never pass any return to a non-bracketed prompt, including a trailing
    // newline. Drop the queued Enter on a partial or rejected paste.
    auto end = text->find('\n');
    if (end != string::npos && !bracketed(t->vte)) {
        if (!end)
            return p->notice("First line is empty. Nothing pasted.");
        t->paste(text->substr(0, end));
        return p->notice("Bracketed paste is off. Only the first line was pasted.");
    }
    t->paste(*text);
    if (p->enter && p->target()) {
        t->note_input();
        vte_terminal_feed_child(t->vte, "\r", 1);
    }
}
} // namespace

optional<string> clipboard_draft(string_view input) {
    if (input.empty() || input.size() > 1024 * 1024 || !g_utf8_validate(input.data(), input.size(), nullptr))
        return nullopt;
    // The text must not close its own bracketed frame, send a keyboard
    // control byte, or disguise a line boundary in the prompt.
    if (input.find("\u2028") != input.npos || input.find("\u2029") != input.npos)
        return nullopt;
    string text;
    text.reserve(input.size());
    for (size_t i = 0; i < input.size(); ++i) {
        unsigned char c = input[i];
        if (c == '\r') {
            if (i + 1 < input.size() && input[i + 1] == '\n')
                ++i;
            text += '\n';
        } else if ((c < 32 && c != '\n' && c != '\t') || c == 127 ||
                   (c == 0xc2 && i + 1 < input.size() && static_cast<unsigned char>(input[i + 1]) <= 0x9f))
            return nullopt;
        else
            text += c;
    }
    return text;
}

void paste_prompt(GtkWindow *window, const shared_ptr<Terminal> &term, function<bool()> same_pane,
                  function<void(string)> notice) {
    auto *active = slot(window);
    if (!active) {
        active = new Slot;
        g_object_set_data_full(G_OBJECT(window), key, active,
                               [](gpointer data) { delete static_cast<Slot *>(data); });
        g_signal_connect(window, "notify::focus-widget", G_CALLBACK(refocus), nullptr);
        g_signal_connect(window, "notify::is-active", G_CALLBACK(refocus), nullptr);
        g_signal_connect(window, "notify::visible", G_CALLBACK(refocus), nullptr);
    }
    active->reset();
    auto p = make_shared<Pending>();
    p->window = window;
    p->source = term;
    p->sequence = term->last_sequence();
    p->same_pane = std::move(same_pane);
    p->notice = std::move(notice);
    if (!p->target())
        return p->notice("Focus an idle terminal before pasting.");
    *active = p;
    weak_ptr<Pending> weak = p;
    ui::later(
        [weak] {
            auto p = weak.lock();
            if (p && slot(p->window) && *slot(p->window) == p) {
                slot(p->window)->reset();
                if (p->target())
                    p->notice("Clipboard timed out. Pending input cancelled.");
            }
        },
        3000);
    read_clipboard_text(gtk_widget_get_clipboard(term->widget()), p->io,
                        [weak](optional<string> text) { ready(weak, std::move(text)); });
}

bool pending_paste_key(GtkWindow *window, guint keyval, guint code, int mods, bool bound, CardEnter &held) {
    auto *active = slot(window);
    if (!active || !*active || (keyval >= GDK_KEY_Shift_L && keyval <= GDK_KEY_Hyper_R))
        return false;
    auto p = *active;
    bool submit = CardEnter::matches(keyval) ||
                  (mods == GDK_CONTROL_MASK && (keyval == GDK_KEY_j || keyval == GDK_KEY_m));
    if (submit && !bound) {
        held.claim(keyval, code);
        // Only an ordinary Enter can authorize one submission. Never
        // turn a modified Enter chord or a custom shortcut into Return.
        if (!mods && p->target())
            p->enter = true;
        else {
            active->reset();
            if (p->target())
                p->notice("Clipboard read and pending input cancelled.");
        }
        return true;
    }
    // Do not replay arbitrary physical keys or IME edits into another
    // process. Let a new edit or shortcut supersede the outstanding read.
    active->reset();
    if (p->target())
        p->notice("Clipboard read cancelled by new input.");
    return !bound && keyval == GDK_KEY_Escape;
}
} // namespace temper
