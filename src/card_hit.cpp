#include "card_hit.hpp"
#include "block_filter.hpp"
#include <algorithm>
#include <memory>
#include <string_view>

namespace temper {
namespace {
constexpr auto key = "temper-card-hit";
struct Mark {
    GtkLabel *label;
    PangoAttrList *before, *marked;
    guint timer = 0;

    ~Mark() {
        if (timer)
            g_source_remove(timer);
        if (before)
            pango_attr_list_unref(before);
        pango_attr_list_unref(marked);
    }
};

void clear(GtkLabel *label) {
    std::unique_ptr<Mark> mark(static_cast<Mark *>(g_object_steal_data(G_OBJECT(label), key)));
    if (!mark)
        return;
    g_signal_handlers_disconnect_by_data(label, mark.get());
    // A different owner may have replaced the attributes while the mark was live.
    if (gtk_label_get_attributes(label) == mark->marked)
        gtk_label_set_attributes(label, mark->before);
}
} // namespace

bool mark_card_hit(GtkWidget *card, const Block &record, const SearchPreview::Document &doc,
                   const SearchPreview::Hit &hit) {
    using std::string_view;
    if (!card || !doc.output || !record.output_available || record.id != doc.id ||
        record.output_truncated != doc.truncated || record.private_record != doc.private_record ||
        hit.begin < 0 || hit.end <= hit.begin ||
        (hit.line < doc.unsafe_lines.size() && doc.unsafe_lines[hit.line]))
        return false;
    // The marker and the first retained line can be synthetic or incomplete.
    if (doc.truncated && (!doc.text.starts_with("[... truncated ...]\n") || hit.line < 2))
        return false;
    auto *out = gtk_widget_get_last_child(card);
    if (!GTK_IS_LABEL(out) || !gtk_widget_get_mapped(out) || !gtk_label_get_selectable(GTK_LABEL(out)) ||
        !gtk_widget_has_css_class(out, "monospace") ||
        g_object_get_data(G_OBJECT(out), "temper-card-filtered"))
        return false;
    auto *label = GTK_LABEL(out);
    string_view shown = gtk_label_get_text(label);
    if (gtk_label_get_use_markup(label) || gtk_label_get_ellipsize(label) != PANGO_ELLIPSIZE_NONE ||
        gtk_label_get_lines(label) >= 0 || shown != block_preview(record.output))
        return false;
    // Exclude the UI suffix even if the underlying text happens to contain it.
    constexpr string_view more = "\n… Open Review for retained output";
    if (shown.ends_with(more))
        shown.remove_suffix(more.size());
    if (!record.output.starts_with(shown) || !g_utf8_validate(shown.data(), shown.size(), nullptr) ||
        hit.end > g_utf8_strlen(shown.data(), shown.size()))
        return false;

    // Search uses character offsets, Pango uses byte indices. Never re-search by text.
    auto begin = size_t(g_utf8_offset_to_pointer(shown.data(), hit.begin) - shown.data());
    auto end = size_t(g_utf8_offset_to_pointer(shown.data(), hit.end) - shown.data());
    auto prefix = shown.substr(0, begin);
    if (!doc.text.starts_with(shown.substr(0, end)) || hit.first != prefix.rfind('\n') + 1 ||
        hit.line != size_t(std::count(prefix.begin(), prefix.end(), '\n')) ||
        hit.last != std::min(doc.text.find('\n', hit.first), doc.text.size()) || end > hit.last)
        return false;

    // Do not underline a different glyph when a regex selects part of a cluster.
    int count = 0;
    auto *points = pango_layout_get_log_attrs_readonly(gtk_label_get_layout(label), &count);
    if (hit.end >= count || !points[hit.begin].is_cursor_position || !points[hit.end].is_cursor_position)
        return false;

    clear(label);
    auto *before = gtk_label_get_attributes(label);
    auto *marked = before ? pango_attr_list_copy(before) : pango_attr_list_new();
    auto *underline = pango_attr_underline_new(PANGO_UNDERLINE_DOUBLE);
    underline->start_index = begin;
    underline->end_index = end;
    pango_attr_list_change(marked, underline);

    auto *mark = new Mark{label, before ? pango_attr_list_ref(before) : nullptr, marked};
    g_object_set_data_full(G_OBJECT(label), key, mark, [](gpointer p) { delete static_cast<Mark *>(p); });
    g_signal_connect(label, "notify::label",
                     G_CALLBACK(+[](GtkLabel *l, GParamSpec *, gpointer) { clear(l); }), mark);
    g_signal_connect(label, "unmap", G_CALLBACK(+[](GtkLabel *l, gpointer) { clear(l); }), mark);
    mark->timer = g_timeout_add(
        1400,
        [](gpointer data) -> gboolean {
            auto *m = static_cast<Mark *>(data);
            m->timer = 0;
            clear(m->label);
            return G_SOURCE_REMOVE;
        },
        mark);
    gtk_label_set_attributes(label, marked);
    return true;
}
} // namespace temper
