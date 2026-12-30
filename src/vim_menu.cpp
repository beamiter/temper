#include "ide.hpp"
#include "ui.hpp"
#include "vim_view.hpp"
#include <array>

namespace temper {
namespace {
using namespace std;
using namespace ui;
using vim::LanguageAction;
using vim::LanguageReply;

constexpr array titles{"Go to definition", "Hover documentation", "Find references", "Format buffer…",
                       "Rename symbol…"};
constexpr array providers{"LspGotoDefinition or Vim tags", "LspHover", "LspShowReferences", "LspFormat",
                          "LspRename"};

GtkWidget *note(GtkWidget *box, const string &text) {
    auto *w = add(box, label(text));
    gtk_label_set_ellipsize(GTK_LABEL(w), PANGO_ELLIPSIZE_NONE);
    gtk_label_set_wrap(GTK_LABEL(w), true);
    gtk_label_set_max_width_chars(GTK_LABEL(w), 38);
    return w;
}

const char *explain(const string &status) {
    if (status == "offline")
        return "Vim bridge unavailable. Return to the original Vim 9 editor.";
    if (status == "busy")
        return "Return to Normal mode in a file and finish any pending command.";
    if (status == "changed")
        return "The buffer, cursor or provider changed. Reopen Code and review again.";
    if (status == "missing")
        return "No matching Vim tag was found.";
    if (status == "invalid")
        return "Action unavailable. Check the provider, symbol and buffer permissions.";
    if (status == "timeout")
        return "No reply. Check Vim before retrying. The request may already have started.";
    return "Vim could not run this action. Check :messages and the language plugin.";
}

struct Menu : enable_shared_from_this<Menu> {
    weak_ptr<Terminal> terminal;
    GtkWindow *parent{};
    GtkWidget *popover{}, *hint{}, *status{};
    array<GtkWidget *, titles.size()> buttons{};
    LanguageReply context;
    unsigned generation = 0;

    void inspect() {
        context = {};
        for (auto *button : buttons)
            gtk_widget_set_sensitive(button, false);
        gtk_label_set_text(GTK_LABEL(hint), "Checking Vim…");
        auto t = terminal.lock();
        if (!t)
            return;
        vim::language_request(t->vte, LanguageAction::Inspect, 0, {},
                              [weak = weak_from_this(), generation = ++generation](LanguageReply reply) {
                                  auto menu = weak.lock();
                                  if (!menu || generation != menu->generation ||
                                      !gtk_widget_get_mapped(menu->popover))
                                      return;
                                  menu->show(reply);
                              });
    }

    void show(const LanguageReply &reply) {
        if (reply.status != "ready")
            return gtk_label_set_text(GTK_LABEL(hint), explain(reply.status));
        context = reply;
        for (size_t i = 0; i < titles.size(); ++i) {
            bool available = reply.capabilities[i] != '0';
            auto text = string(titles[i]) + (!available                     ? "   ·   unavailable"
                                             : reply.capabilities[i] == '2' ? "   ·   tags"
                                                                            : "");
            gtk_button_set_label(GTK_BUTTON(buttons[i]), text.c_str());
            gtk_widget_set_sensitive(buttons[i], available);
        }
        gtk_label_set_text(
            GTK_LABEL(hint),
            reply.capabilities == "00000"
                ? "No actions available. Check Vim LSP or tags and place the cursor on a symbol."
                : "Vim provides these actions. Edits require a writable buffer and undo.");
    }

    void send(LanguageAction action, unsigned ticket, const string &name = {}) {
        auto t = terminal.lock();
        if (!t)
            return;
        gtk_widget_grab_focus(t->widget());
        vim::language_request(t->vte, action, ticket, name, [weak = weak_from_this()](LanguageReply result) {
            auto menu = weak.lock();
            if (!menu || !gtk_widget_get_mapped(menu->status))
                return;
            if (result.status == "sent" || result.status == "tag") {
                auto text = result.status == "tag" ? "Vim tag" : "Sent to Vim";
                gtk_label_set_text(GTK_LABEL(menu->status), text);
                gtk_widget_set_tooltip_text(menu->status,
                                            "Check Vim for results and language service messages.");
                return;
            }
            auto *panel = pad(column(12), 16);
            auto *window = dialog(menu->parent, "Vim language tools", 370, -1, panel);
            note(panel, explain(result.status));
            add(panel, button("Close", [window] { gtk_window_destroy(window); }));
            gtk_window_present(window);
        });
    }

    void activate(size_t index) {
        if (context.status != "ready" || context.capabilities[index] == '0')
            return;
        auto action = LanguageAction(index + 1);
        auto ticket = context.ticket;
        context.ticket = 0;
        gtk_popover_popdown(GTK_POPOVER(popover));
        if (action != LanguageAction::Rename && action != LanguageAction::Format)
            return send(action, ticket);
        bool rename = action == LanguageAction::Rename;
        auto *panel = pad(column(10), 16);
        auto *window = dialog(parent, rename ? "Rename symbol" : "Format buffer", 420, -1, panel);
        GtkWidget *entry = nullptr;
        if (rename) {
            note(panel, "Rename " + context.symbol + " using LspRename. The plugin may edit multiple files.");
            entry = add(panel, gtk_entry_new());
            gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "New identifier");
            gtk_entry_set_max_length(GTK_ENTRY(entry), 129);
        } else
            note(panel, "Run LspFormat on the current Vim buffer?");
        note(panel, "Review the plugin's changes in Vim. Undo availability can vary by buffer.");
        auto *actions = add(panel, row());
        auto *cancel = add(actions, button("Cancel", [window] { gtk_window_destroy(window); }));
        add(actions, expand(label("")));
        auto *apply = add(actions, button(rename ? "Rename" : "Format", [weak = weak_from_this(), action,
                                                                         ticket, entry, window] {
                              string name = entry ? gtk_editable_get_text(GTK_EDITABLE(entry)) : "";
                              gtk_window_destroy(window);
                              if (auto menu = weak.lock())
                                  menu->send(action, ticket, name);
                          }));
        if (entry) {
            gtk_widget_set_sensitive(apply, false);
            note(panel, "Use a different name with up to 128 ASCII letters, digits or underscores. Start "
                        "with a letter or underscore.");
            connect(entry, "changed", [entry, apply, old = context.symbol] {
                string_view name = gtk_editable_get_text(GTK_EDITABLE(entry));
                gtk_widget_set_sensitive(apply, name != old && vim::identifier(name));
            });
        }
        gtk_window_present(window);
        gtk_widget_grab_focus(entry ? entry : cancel);
    }
};
} // namespace

GtkWidget *vim_language_menu(const shared_ptr<Terminal> &term, GtkWindow *parent, GtkWidget *status) {
    auto menu = make_shared<Menu>();
    menu->terminal = term;
    menu->parent = parent;
    menu->status = status;
    auto *button = gtk_menu_button_new();
    gtk_menu_button_set_label(GTK_MENU_BUTTON(button), "Code");
    gtk_widget_set_tooltip_text(button, "Vim language tools and tags");
    auto *popover = menu->popover = gtk_popover_new();
    auto *box = pad(column(2), 6);
    gtk_popover_set_child(GTK_POPOVER(popover), box);
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(button), popover);
    for (size_t i = 0; i < titles.size(); ++i) {
        auto *w = menu->buttons[i] =
            add(box, styled(ui::button(titles[i], [menu, i] { menu->activate(i); }, providers[i]), "flat"));
        gtk_widget_set_sensitive(w, false);
        gtk_label_set_xalign(GTK_LABEL(gtk_button_get_child(GTK_BUTTON(w))), 0);
    }
    menu->hint = styled(note(box, ""), "dim-label");
    connect(popover, "map", [menu] { menu->inspect(); });
    return button;
}
} // namespace temper
