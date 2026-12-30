#include "block_filter.hpp"
#include "window.hpp"

#include <algorithm>

namespace temper {
namespace {
using namespace ui;
using std::string;
using std::string_view;

constexpr auto filter_key = "temper-card-filter";
constexpr auto filtered_key = "temper-card-filtered";

string fold(string_view text) {
    return text.empty() ? string{} : take(g_utf8_casefold(text.data(), text.size()));
}

// Created only for cards whose filter was opened. Keep a snapshot only while
// visible, so edits never dereference a block moved by retention or deletion.
struct Filter {
    GtkWidget *bar, *entry, *match_case, *invert, *output;
    std::weak_ptr<Terminal> owner;
    string snapshot;

    Filter(GtkWidget *card, GtkWidget *label, const std::shared_ptr<Terminal> &term)
        : bar(row(4)), entry(add(bar, expand(gtk_search_entry_new()))),
          match_case(add(bar, styled(gtk_toggle_button_new_with_label("Aa"), "flat"))),
          invert(add(bar, styled(gtk_toggle_button_new_with_label("!"), "flat"))), output(label),
          owner(term) {
        styled(bar, "block-filter");
        visible(bar, false);
        gtk_box_insert_child_after(GTK_BOX(card), bar, gtk_widget_get_first_child(card));
        g_object_set(entry, "placeholder-text", "Filter output lines…", nullptr);
        if (auto *input = gtk_editable_get_delegate(GTK_EDITABLE(entry)); GTK_IS_TEXT(input))
            gtk_text_set_max_length(GTK_TEXT(input), 512);
        gtk_widget_set_tooltip_text(match_case, "Match case");
        gtk_widget_set_tooltip_text(invert, "Hide matching lines");
        add(bar, icon("window-close-symbolic", "Close filter (Esc)", [this] { close(); }));
        connect(entry, "changed", [this] { apply(); });
        connect(match_case, "toggled", [this] { apply(); });
        connect(invert, "toggled", [this] { apply(); });
        auto *keys = gtk_event_controller_key_new();
        gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
        g_signal_connect(keys, "key-pressed", G_CALLBACK(key), this);
        gtk_widget_add_controller(bar, keys);
    }

    static gboolean key(GtkEventControllerKey *, guint value, guint, GdkModifierType state, Filter *self) {
        if (value != GDK_KEY_Escape || (state & gtk_accelerator_get_default_mod_mask()))
            return false;
        self->close();
        return true;
    }

    BlockFilterState state() const {
        return {gtk_editable_get_text(GTK_EDITABLE(entry)),
                bool(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(match_case))),
                bool(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(invert))),
                bool(gtk_widget_get_visible(bar))};
    }

    void apply() {
        auto s = state();
        if (!s.open)
            return;
        auto preview = block_preview(snapshot, s.query, s.match_case, s.invert);
        gtk_label_set_text(GTK_LABEL(output), preview.c_str());
    }

    void close() {
        visible(bar, false);
        gtk_label_set_text(GTK_LABEL(output), block_preview(snapshot).c_str());
        g_object_set_data(G_OBJECT(output), filtered_key, nullptr);
        string{}.swap(snapshot);
        if (auto t = owner.lock())
            gtk_widget_grab_focus(t->widget());
    }

    void open(const Block &block) {
        snapshot = block.output;
        // Keep the entire card out of remote history even when the entry is
        // briefly empty while replacing a query.
        g_object_set_data(G_OBJECT(output), filtered_key, GINT_TO_POINTER(1));
        visible(bar, true);
        apply();
    }
};

Filter *editor(Pane *p, GtkWidget *card) {
    auto *output = card ? gtk_widget_get_last_child(card) : nullptr;
    if (!GTK_IS_LABEL(output))
        return nullptr;
    auto *filter = static_cast<Filter *>(g_object_get_data(G_OBJECT(card), filter_key));
    if (!filter) {
        filter = new Filter(card, output, p->term);
        g_object_set_data_full(G_OBJECT(card), filter_key, filter,
                               [](gpointer data) { delete static_cast<Filter *>(data); });
    }
    return filter;
}
} // namespace

std::string block_preview(std::string_view output, std::string_view query, bool match_case, bool invert) {
    constexpr size_t max_bytes = 4096, max_lines = 24;
    auto needle = match_case ? string(query) : fold(query);
    string preview;
    size_t lines = 0;
    while (!output.empty()) {
        auto end = output.find('\n');
        auto line = output.substr(0, end == string_view::npos ? output.size() : end + 1);
        output.remove_prefix(line.size());
        if (!query.empty()) {
            bool hit =
                match_case ? line.find(needle) != string_view::npos : fold(line).find(needle) != string::npos;
            if (hit == invert)
                continue;
        }
        auto count = std::min(line.size(), max_bytes - preview.size());
        if (lines == max_lines || count < line.size()) {
            if (lines < max_lines) {
                while (count && (static_cast<unsigned char>(line[count]) & 0xc0) == 0x80)
                    --count;
                preview.append(line.substr(0, count));
            }
            return preview + "\n… Open Review for retained output";
        }
        preview.append(line);
        ++lines;
    }
    // A label already gives its final line a full row. Keep the original
    // terminator in the snapshot for copying, comparing and exporting.
    if (query.empty() && preview.ends_with('\n'))
        preview.pop_back();
    return preview.empty() && !query.empty() ? "No matching lines" : preview;
}

bool toggle_block_filter(Pane *p) {
    if (!p || (p->mode != "block" && p->mode != "chat") || p->running || p->blocks.empty() ||
        !gtk_widget_get_visible(p->feed))
        return false;
    int index = p->index < 0 ? int(p->blocks.size()) - 1 : p->index;
    if (index >= int(p->blocks.size()))
        return false;
    const auto &block = p->blocks[index];
    if (!block.output_available || block.output.empty())
        return false;
    auto *card = gtk_widget_get_first_child(p->list);
    for (int i = 0; card && i < index; ++i)
        card = gtk_widget_get_next_sibling(card);
    auto *filter = editor(p, card);
    if (!filter)
        return false;
    if (gtk_widget_get_visible(filter->bar)) {
        filter->close();
    } else {
        filter->open(block);
        visible(filter->output, true);
        gtk_widget_grab_focus(filter->entry);
    }
    return true;
}

std::optional<BlockFilterState> block_filter_state(GtkWidget *card) {
    if (auto *filter = static_cast<Filter *>(g_object_get_data(G_OBJECT(card), filter_key)))
        return filter->state();
    return {};
}

void restore_block_filter(Pane *p, GtkWidget *card, const BlockFilterState &state) {
    if (!p || p->blocks.empty() || !p->blocks.back().output_available || p->blocks.back().output.empty())
        return;
    if (auto *filter = editor(p, card)) {
        gtk_editable_set_text(GTK_EDITABLE(filter->entry), state.query.c_str());
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(filter->match_case), state.match_case);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(filter->invert), state.invert);
        if (state.open)
            filter->open(p->blocks.back());
    }
}
} // namespace temper
