#include "prompt_paste.hpp"
#include "clipboard_text.hpp"
#include "paste_order.hpp"
#include "ui.hpp"
#include <optional>
#include <string_view>

namespace temper {
namespace {
using namespace std;
constexpr auto key = "temper-prompt-read";
constexpr auto timeout = "Clipboard timed out. Pending input cancelled.";
constexpr auto full = "Clipboard queue full. Pending input cancelled.";
constexpr auto after_enter = "Input after Enter. Clipboard and pending input cancelled.";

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
    PasteOrder order;
    gulong commit = 0, unmap = 0;
    bool delivering = false;
    ~Pending() {
        if (auto t = source.lock())
            for (auto id : {commit, unmap})
                if (id && g_signal_handler_is_connected(t->vte, id))
                    g_signal_handler_disconnect(t->vte, id);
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

bool current(const Slot &p) {
    auto *active = slot(p->window);
    return active && *active == p;
}
void cancel(Slot p, const char *message = nullptr) {
    if (!current(p))
        return;
    slot(p->window)->reset();
    if (message && p->target())
        p->notice(message);
}
void unmapped(GtkWidget *widget, GtkWindow *window) {
    if (auto *active = slot(window); active && *active)
        if (auto t = (*active)->source.lock(); t && t->widget() == widget)
            active->reset();
}
void committed(VteTerminal *term, const char *, guint, GtkWindow *window) {
    // An IME, middle-click paste or another input source edited the live
    // prompt independently. Never apply a queued submission to that draft.
    auto *active = slot(window);
    if (active && *active && !(*active)->delivering)
        if (auto t = (*active)->source.lock(); t && t->vte == term)
            cancel(*active, "Clipboard read cancelled by new input.");
}

void ready(const weak_ptr<Pending> &weak, size_t ticket, optional<string> raw) {
    auto p = weak.lock();
    if (!p || !current(p))
        return;
    if (!p->target())
        return cancel(p);
    if (p->order.expired(g_get_monotonic_time()))
        return cancel(p, timeout);
    if (!raw || raw->empty())
        return cancel(p, "Clipboard unavailable, empty or too large. Pending input cancelled.");
    auto text = clipboard_draft(*raw);
    if (!text)
        return cancel(p, "Paste cancelled. Clipboard contains unsupported control characters.");
    if (!p->order.complete(ticket, std::move(*text)))
        return cancel(p, full);
    if (p->delivering)
        return;
    p->delivering = true;
    while (auto next = p->order.take()) {
        auto t = p->target();
        if (!current(p) || !t)
            return cancel(p);
        // A partial paste also rejects every later edit, paste and Enter.
        auto end = next->find('\n');
        if (end != string::npos && !bracketed(t->vte)) {
            if (!end)
                return cancel(p, "First line is empty. Pending input cancelled.");
            if (current(p) && p->target())
                t->paste(next->substr(0, end));
            return cancel(p, "Bracketed paste is off. Only the first line was pasted.");
        }
        if (!current(p) || !p->target())
            return cancel(p);
        t->paste(*next);
    }
    p->delivering = false;
    if (!current(p) || !p->order.empty())
        return;
    slot(p->window)->reset();
    if (auto t = p->target(); t && p->order.sealed()) {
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
    auto p = *active;
    if (p) {
        if (p->target() != term || !same_pane())
            return cancel(p);
        if (p->order.sealed())
            return cancel(p, after_enter);
    } else {
        p = make_shared<Pending>();
        p->window = window;
        p->source = term;
        p->sequence = term->last_sequence();
        p->same_pane = std::move(same_pane);
        p->notice = std::move(notice);
        if (!p->target())
            return p->notice("Focus an idle terminal before pasting.");
        *active = p;
        p->commit =
            g_signal_connect_object(term->vte, "commit", G_CALLBACK(committed), window, G_CONNECT_DEFAULT);
        p->unmap =
            g_signal_connect_object(term->vte, "unmap", G_CALLBACK(unmapped), window, G_CONNECT_DEFAULT);
    }
    auto now = g_get_monotonic_time();
    if (p->order.expired(now))
        return cancel(p, timeout);
    auto ticket = p->order.reserve(now);
    if (!ticket)
        return cancel(p, full);
    weak_ptr<Pending> weak = p;
    ui::later(
        [weak] {
            if (auto p = weak.lock(); p && p->order.expired(g_get_monotonic_time()))
                cancel(p, timeout);
        },
        PasteOrder::timeout_ms);
    read_clipboard_text(gtk_widget_get_clipboard(term->widget()), p->io,
                        [weak, ticket](optional<string> text) { ready(weak, ticket, std::move(text)); });
}

bool pending_paste_key(GtkWindow *window, guint keyval, guint code, int mods, bool bound, CardEnter &held,
                       bool paste) {
    auto *active = slot(window);
    if (!active || !*active || (keyval >= GDK_KEY_Shift_L && keyval <= GDK_KEY_Hyper_R))
        return false;
    auto p = *active;
    auto lower = gdk_keyval_to_lower(keyval);
    bool submit = CardEnter::matches(keyval) ||
                  ((mods & GDK_CONTROL_MASK) && (lower == GDK_KEY_j || lower == GDK_KEY_m));
    auto target = p->target();
    if (!target || p->order.expired(g_get_monotonic_time())) {
        cancel(p, timeout);
        if (submit)
            held.claim(keyval, code);
        return submit || paste || !bound;
    }
    if (paste) {
        // A repeat belongs to the original prompt. Never fall through to
        // native VTE paste if a foreground job has just taken the terminal.
        paste_prompt(window, target, p->same_pane, p->notice);
        return true;
    }
    if (submit && !bound) {
        held.claim(keyval, code);
        // Only an ordinary Enter can authorize one submission. Never
        // turn a modified Enter chord or a custom shortcut into Return.
        if (!mods)
            p->order.submit();
        else
            cancel(p, "Clipboard read and pending input cancelled.");
        return true;
    }
    // Only direct, printable ASCII keyvals are text. Never reconstruct dead
    // keys, composition, control chords, navigation or arbitrary key events.
    if (!bound && (!mods || mods == GDK_SHIFT_MASK) && keyval >= 0x20 && keyval <= 0x7e) {
        if (!p->order.type(keyval))
            cancel(p, p->order.sealed() ? after_enter : full);
        return true;
    }
    cancel(p, "Clipboard read cancelled by new input.");
    return !bound && (keyval == GDK_KEY_Escape || keyval == GDK_KEY_Tab || keyval == GDK_KEY_ISO_Left_Tab);
}
} // namespace temper
