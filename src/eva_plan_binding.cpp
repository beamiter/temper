#include "eva_plan_binding.hpp"
#include "eva_channel.hpp"
#include "ui.hpp"
#include <algorithm>

namespace temper::plans {
using namespace std;
using namespace ui;

string suggestion_text(const EvaSuggestion &item) {
    return "Suggestion  ·  " + item.title + "\n" + item.goal + "\n\nReason\n" + item.explanation +
           "\n\nProposal  " + item.id + "\nProposal digest\n" + item.digest;
}

namespace {
string shortened(const string &s) {
    return g_utf8_strlen(s.c_str(), -1) > 42 ? take(g_utf8_substring(s.c_str(), 0, 41)) + "…" : s;
}
struct Chooser : enable_shared_from_this<Chooser> {
    shared_ptr<EvaChannel> channel;
    vector<pair<string, string>> nodes;
    vector<EvaSuggestionPtr> items;
    string scope;
    function<bool()> current;
    function<void(string, EvaSuggestionPtr)> submit;
    GtkWindow *window{};
    GtkWidget *confirm{};
    GtkDropDown *tasks{}, *suggestions{};
    GtkTextBuffer *buffer{};
    bool closed = false, refreshing = false;

    EvaSuggestionPtr selected() const {
        auto index = gtk_drop_down_get_selected(suggestions);
        return index && index <= items.size() ? items[index - 1] : nullptr;
    }
    void close() {
        if (!closed) {
            closed = true;
            gtk_window_destroy(window);
        }
    }
    void preview() {
        if (closed || refreshing)
            return;
        auto index = gtk_drop_down_get_selected(tasks);
        bool chosen = index && index <= nodes.size();
        auto item = selected();
        string body = scope;
        if (chosen)
            body += nodes[index - 1].second + "\n";
        if (item)
            body += suggestion_text(*item);
        else
            body += items.empty() ? "No eligible task suggestions in this pane."
                                  : "Choose a task suggestion to read its goal and reason.";
        gtk_text_buffer_set_text(buffer, body.c_str(), -1);
        GtkTextIter start;
        gtk_text_buffer_get_start_iter(buffer, &start);
        gtk_text_buffer_place_cursor(buffer, &start);
        gtk_widget_set_sensitive(confirm, chosen && item && current());
    }
    void refresh() {
        if (closed)
            return;
        if (!channel->active() || !current())
            return close();
        auto fresh = eva_suggestions(channel);
        if (fresh == items && gtk_drop_down_get_model(suggestions))
            return;
        // Reordering is harmless. A replacement with the same visible title
        // or ID must never inherit the user's selection.
        auto item = selected();
        items = move(fresh);
        refreshing = true;
        g_autoptr(GtkStringList) names = gtk_string_list_new(nullptr);
        gtk_string_list_append(names, "Choose a task suggestion");
        guint index = 0;
        for (size_t i = 0; i < items.size(); ++i) {
            const auto &row = items[i];
            gtk_string_list_append(names, (to_string(i + 1) + "  ·  " + shortened(row->title)).c_str());
            if (row == item)
                index = i + 1;
        }
        gtk_drop_down_set_model(suggestions, G_LIST_MODEL(names));
        gtk_drop_down_set_selected(suggestions, index);
        refreshing = false;
        preview();
    }
    void approve() {
        if (closed || refreshing)
            return;
        auto index = gtk_drop_down_get_selected(tasks);
        auto item = selected();
        refresh();
        if (closed || !index || index > nodes.size() || !item || item != selected())
            return;
        auto node = nodes[index - 1].first;
        close();
        if (channel->active() && current())
            submit(move(node), move(item));
    }
    void build(GtkWindow *parent) {
        auto self = shared_from_this();
        auto *box = pad(column(10), 16);
        window = dialog(parent, "Bind a task suggestion", 660, 540, box);
        auto dropdown = [&](const char *name) {
            auto *w = add(box, gtk_drop_down_new(nullptr, nullptr));
            gtk_widget_set_name(w, name);
            gtk_drop_down_set_enable_search(GTK_DROP_DOWN(w), true);
            return GTK_DROP_DOWN(w);
        };
        tasks = dropdown("temper-bind-node");
        g_autoptr(GtkStringList) names = gtk_string_list_new(nullptr);
        gtk_string_list_append(names, "Choose a ready node");
        for (const auto &[id, details] : nodes)
            gtk_string_list_append(names, shortened(id).c_str());
        gtk_drop_down_set_model(tasks, G_LIST_MODEL(names));
        gtk_drop_down_set_selected(tasks, 0);
        suggestions = dropdown("temper-bind-suggestion");
        auto *view = gtk_text_view_new();
        gtk_text_view_set_editable(GTK_TEXT_VIEW(view), false);
        gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_WORD_CHAR);
        buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
        gtk_text_buffer_set_enable_undo(buffer, false);
        add(box, scroll(view));
        auto *note = add(box, label("Binding reserves this suggestion for a plan. You can bind it again or "
                                    "decline it in Needs you. Handoff requires separate approval.",
                                    "muted"));
        gtk_label_set_ellipsize(GTK_LABEL(note), PANGO_ELLIPSIZE_NONE);
        gtk_label_set_wrap(GTK_LABEL(note), true);
        gtk_label_set_max_width_chars(GTK_LABEL(note), 76);
        auto *buttons = add(box, row());
        add(buttons, button("Cancel", [self] { self->close(); }));
        confirm = add(buttons, button("Bind suggestion", [self] { self->approve(); }));
        for (auto *picker : {tasks, suggestions}) {
            using Weak = weak_ptr<Chooser>;
            g_signal_connect_data(
                picker, "notify::selected", G_CALLBACK(+[](GObject *, GParamSpec *, gpointer data) {
                    if (auto chooser = static_cast<Weak *>(data)->lock())
                        chooser->preview();
                }),
                new Weak(self), +[](gpointer data, GClosure *) { delete static_cast<Weak *>(data); },
                GConnectFlags(0));
        }
        connect(GTK_WIDGET(window), "unrealize", [self] { self->closed = true; });
        refresh();
        if (!closed)
            gtk_window_present(window);
    }
};
} // namespace

function<void()> choose_suggestion(GtkWindow *parent, shared_ptr<EvaChannel> channel,
                                   vector<pair<string, string>> nodes, string scope, function<bool()> current,
                                   function<void(string, EvaSuggestionPtr)> bind) {
    auto chooser = make_shared<Chooser>();
    chooser->channel = move(channel);
    chooser->scope = move(scope);
    chooser->nodes = move(nodes);
    chooser->current = move(current);
    chooser->submit = move(bind);
    chooser->build(parent);
    return [weak = weak_ptr<Chooser>(chooser)] {
        if (auto live = weak.lock())
            live->refresh();
    };
}
} // namespace temper::plans
