#include "phone.hpp"
#include "media.hpp"
#include "phone_link.hpp"
#include "phone_screen.hpp"
#include "ui.hpp"
#include <algorithm>
#include <map>
#include <unistd.h>

namespace temper {
namespace {
using namespace std;
using namespace ui;
constexpr auto control_id = "temper-phone-control";

const char *field(JsonObject *obj, const char *name) {
    auto *n = json_object_get_member(obj, name);
    return n && json_node_get_value_type(n) == G_TYPE_STRING ? json_node_get_string(n) : nullptr;
}
JsonObject *reply(const char *status) {
    auto *result = json_object_new();
    json_object_set_string_member(result, "status", status);
    return result;
}
bool allowed_text(const string &s) {
    if (s.empty() || s.size() > 4000 || !g_utf8_validate(s.data(), s.size(), nullptr))
        return false;
    for (auto p = s.data(); p < s.data() + s.size(); p = g_utf8_next_char(p)) {
        auto c = g_utf8_get_char(p);
        if (g_unichar_iscntrl(c) || c == 0x061c || c == 0x200e || c == 0x200f ||
            (c >= 0x2028 && c <= 0x202e) || (c >= 0x2066 && c <= 0x2069))
            return false;
    }
    return true;
}

struct Control {
    GtkWindow *win{};
    GtkWidget *button{};
    function<shared_ptr<Terminal>()> target;
    function<void(string)> notify;
    function<PhoneCards()> cards;
    weak_ptr<Terminal> shared;
    unique_ptr<PhoneLink> link;
    guint timer{};
    string id;
    uint64_t connection{};
    uint32_t generation{};
    bool writable{}, observed{}, history{}, card_mode{};
    PhoneCardTail tail;
    void connected(uint64_t epoch, const Terminal &terminal) {
        if (!connection) {
            connection = epoch;
            tail.after = terminal.last_sequence();
        }
    }
    ~Control() {
        if (timer)
            g_source_remove(timer);
    }

    bool current(const shared_ptr<Terminal> &t) const {
        return t && t->alive() && t == target() && phone_screen_safe(t->vte) &&
               (!history || card_mode == (cards().blocks != nullptr));
    }
    JsonObject *answer(JsonObject *request) {
        auto t = shared.lock();
        const auto epoch = link->connection();
        if (!epoch || !current(t) || (connection && epoch != connection))
            return reply("gone");
        connected(epoch, *t);
        auto *operation = field(request, "op");
        if (!operation)
            return reply("invalid");
        string_view op = operation;
        auto size = json_object_get_size(request);
        if (op == "list" && size == 1) {
            auto *pane = json_object_new();
            json_object_set_string_member(pane, "id", id.c_str());
            json_object_set_string_member(pane, "app", "temper");
            json_object_set_int_member(pane, "pid", getpid());
            json_object_set_int_member(pane, "number", 1);
            json_object_set_string_member(pane, "label", "Temper");
            json_object_set_boolean_member(pane, "writable", writable);
            auto *panes = json_array_new();
            json_array_add_object_element(panes, pane);
            auto *r = reply("catalog");
            json_object_set_array_member(r, "panes", panes);
            return r;
        }
        auto *pane = field(request, "pane");
        if (!pane)
            return reply("invalid");
        if (id != pane)
            return reply("gone");
        if (op == "read") {
            auto *known = field(request, "known");
            if (size != (known ? 3u : 2u) || (known && string_view(known).size() > 32))
                return reply("invalid");
            set<uint64_t> expanded;
            if (history && card_mode) {
                auto [blocks, list] = cards();
                if (!blocks || !list)
                    return reply("gone");
                auto *card = gtk_widget_get_first_child(list);
                for (auto &block : *blocks) {
                    if (!card)
                        break;
                    auto *output = gtk_widget_get_last_child(card);
                    if (output && GTK_IS_LABEL(output) && gtk_widget_is_visible(output) &&
                        !g_object_get_data(G_OBJECT(output), "temper-card-filtered"))
                        expanded.insert(block.id);
                    card = gtk_widget_get_next_sibling(card);
                }
            }
            auto *frame =
                phone_frame(t->vte, generation, writable, {history, card_mode ? &tail : nullptr, &expanded});
            if (!frame)
                return reply("busy");
            if (known && observed && g_strcmp0(known, field(frame, "revision")) == 0) {
                json_object_unref(frame);
                return reply("unchanged");
            }
            observed = true;
            auto *r = reply("frame");
            json_object_set_object_member(r, "frame", frame);
            return r;
        }
        if (op != "write" || size != 4)
            return reply("invalid");
        if (!writable)
            return reply("read_only");
        auto *gen = json_object_get_member(request, "generation");
        auto *data = json_object_get_member(request, "input");
        if (!gen || json_node_get_value_type(gen) != G_TYPE_INT64 || !data || !JSON_NODE_HOLDS_OBJECT(data))
            return reply("invalid");
        if (!observed || json_node_get_int(gen) != generation)
            return reply("gone");
        auto bytes = phone_input(json_node_get_object(data));
        if (!bytes)
            return reply("invalid");
        // The broker has no byte-stream or shell-command operation. Each
        // permitted key or text+submit is admitted once as one VTE event.
        if (!vte_terminal_get_input_enabled(t->vte))
            return reply("busy");
        if (bytes->ends_with('\r'))
            t->note_input();
        vte_terminal_feed_child(t->vte, bytes->data(), bytes->size());
        return reply("accepted");
    }
    void stop() {
        if (timer)
            g_source_remove(std::exchange(timer, 0));
        link.reset();
        shared.reset();
        connection = 0;
        observed = writable = history = card_mode = false;
        tail = {};
        gtk_button_set_label(GTK_BUTTON(button), "Phone");
        gtk_widget_remove_css_class(button, "destructive-action");
    }
    void start(const shared_ptr<Terminal> &t, bool input, bool share_history, bool show_cards) {
        if (!current(t) || link || !phone_enabled() ||
            (share_history && show_cards != (cards().blocks != nullptr)))
            return notify("Select an eligible local shell");
        shared = t;
        history = share_history;
        card_mode = show_cards;
        writable = input && !g_strcmp0(g_getenv("JTERM_REMOTE"), "on");
        id = take(g_uuid_string_random());
        erase(id, '-');
        generation = g_random_int();
        if (!generation)
            ++generation;
        link = make_unique<PhoneLink>([this](JsonObject *req) { return answer(req); });
        gtk_button_set_label(GTK_BUTTON(button), "Stop · Waiting");
        gtk_widget_add_css_class(button, "destructive-action");
        timer = g_timeout_add(
            40,
            [](gpointer data) -> gboolean {
                auto *self = static_cast<Control *>(data);
                if (auto pane = self->shared.lock(); self->current(pane)) {
                    self->link->tick();
                    auto next = self->link->connection();
                    if (next && (!self->connection || next == self->connection)) {
                        self->connected(next, *pane);
                        auto caption = self->writable ? "Stop · Input" : "Stop · View";
                        if (g_strcmp0(gtk_button_get_label(GTK_BUTTON(self->button)), caption))
                            gtk_button_set_label(GTK_BUTTON(self->button), caption);
                        return G_SOURCE_CONTINUE;
                    }
                    if (!self->connection && !self->link->ended())
                        return G_SOURCE_CONTINUE;
                }
                self->timer = 0;
                self->stop();
                self->notify("Phone sharing ended. Check the pane and broker before sharing again.");
                return G_SOURCE_REMOVE;
            },
            this);
    }
    void toggle() {
        if (link)
            return stop();
        auto t = target();
        if (!current(t))
            return notify("Use a non-private local pane with inline media enabled and no concealed text");
        auto *box = pad(column(14), 22);
        auto *d = dialog(win, "Share this pane", 440, -1, box);
        add(box, label("Share this pane with JWM?", "title"));
        auto *msg = add(
            box,
            label("The local JWM broker can share this terminal screen with paired devices. Visible text can "
                  "include private information. Switching panes or losing the connection stops sharing."));
        gtk_label_set_wrap(GTK_LABEL(msg), true);
        gtk_label_set_max_width_chars(GTK_LABEL(msg), 46);
        gtk_label_set_ellipsize(GTK_LABEL(msg), PANGO_ELLIPSIZE_NONE);
        const bool show_cards = cards().blocks != nullptr;
        auto *past = add(box, gtk_check_button_new_with_mnemonic(
                                  show_cards ? "Include _history · up to 48 lines of new card output"
                                             : "Include _history · up to 48 lines of scrollback"));
        auto *warning =
            add(box,
                label(show_cards
                          ? "Only commands started after connection are included. Output may contain secrets."
                          : "Earlier text may include secrets no longer on screen.",
                      "muted"));
        gtk_label_set_wrap(GTK_LABEL(warning), true);
        gtk_label_set_max_width_chars(GTK_LABEL(warning), 46);
        gtk_label_set_ellipsize(GTK_LABEL(warning), PANGO_ELLIPSIZE_NONE);
        auto *input =
            add(box, gtk_check_button_new_with_mnemonic("Allow _input · devices may run commands as you"));
        visible(input, !g_strcmp0(g_getenv("JTERM_REMOTE"), "on"));
        auto *buttons = add(box, row());
        gtk_widget_set_halign(buttons, GTK_ALIGN_END);
        auto *cancel = add(buttons, ui::button("Cancel", [d] { gtk_window_destroy(d); }));
        auto *share = add(buttons, gtk_button_new_with_mnemonic("_Share"));
        connect(share, "clicked", [this, d, input, past, show_cards, weak = weak_ptr(t)] {
            bool write = gtk_check_button_get_active(GTK_CHECK_BUTTON(input));
            bool share_history = gtk_check_button_get_active(GTK_CHECK_BUTTON(past));
            gtk_window_destroy(d);
            start(weak.lock(), write, share_history, show_cards);
        });
        gtk_window_present(d);
        gtk_widget_grab_focus(cancel);
    }
};
} // namespace

std::optional<std::string> phone_input(JsonObject *input) {
    if (!input)
        return {};
    auto *kind = field(input, "kind");
    if (!kind)
        return {};
    auto count = json_object_get_size(input);
    if (string_view(kind) == "text" && count == 3) {
        auto *s = field(input, "text");
        auto *submit = json_object_get_member(input, "submit");
        if (!s || !allowed_text(s) || !submit || json_node_get_value_type(submit) != G_TYPE_BOOLEAN)
            return {};
        return string(s) + (json_node_get_boolean(submit) ? "\r" : "");
    }
    if (string_view(kind) != "key" || count != 2)
        return {};
    auto *key = field(input, "key");
    if (!key)
        return {};
    static const map<string, string> keys{
        {"enter", "\r"},        {"backspace", "\x7f"},    {"tab", "\t"},      {"back_tab", "\033[Z"},
        {"escape", "\033"},     {"delete", "\033[3~"},    {"up", "\033[A"},   {"down", "\033[B"},
        {"left", "\033[D"},     {"right", "\033[C"},      {"home", "\033[H"}, {"end", "\033[F"},
        {"page_up", "\033[5~"}, {"page_down", "\033[6~"}, {"ctrl_a", "\001"}, {"ctrl_c", "\003"},
        {"ctrl_d", "\004"},     {"ctrl_e", "\005"},       {"ctrl_k", "\013"}, {"ctrl_l", "\014"},
        {"ctrl_r", "\022"},     {"ctrl_u", "\025"},       {"ctrl_w", "\027"}, {"ctrl_z", "\032"}};
    auto i = keys.find(key);
    if (i == keys.end())
        return {};
    return i->second;
}

bool phone_enabled() {
    return !g_strcmp0(g_getenv("JTERM_REMOTE"), "on") || !g_strcmp0(g_getenv("JTERM_REMOTE"), "read");
}
GtkWidget *phone_control(GtkWindow *win, std::function<std::shared_ptr<Terminal>()> target,
                         std::function<void(std::string)> notify, std::function<PhoneCards()> cards) {
    auto *control = new Control;
    control->win = win;
    control->target = std::move(target);
    control->notify = std::move(notify);
    control->cards = std::move(cards);
    control->button =
        ui::button("Phone", [control] { control->toggle(); }, "Share this pane with JWM or stop sharing");
    g_object_set_data_full(G_OBJECT(win), control_id, control,
                           [](gpointer p) { delete static_cast<Control *>(p); });
    return control->button;
}
void phone_completed(GtkWindow *win, const Terminal *terminal, const Block &block) {
    auto *p = static_cast<Control *>(g_object_get_data(G_OBJECT(win), control_id));
    if (!p || !p->history || !p->card_mode || !p->link || !p->connection ||
        p->connection != p->link->connection())
        return;
    auto pane = p->shared.lock();
    if (pane.get() == terminal && p->current(pane))
        p->tail.append(pane->vte, block);
}
void toggle_phone(GtkWindow *win) {
    if (auto *p = static_cast<Control *>(g_object_get_data(G_OBJECT(win), control_id)))
        p->toggle();
}
} // namespace temper
