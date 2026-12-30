#include "eva_materials_ui.hpp"
#include "eva_dialogue.hpp"
#include <cassert>
#include <filesystem>

namespace {
using namespace std;
using namespace temper;
using Object = shared_ptr<JsonObject>;
const EvaContext context{"host", "pane", "project", 7, "task"};
const materials::Packet sample{"project", "sample", 3, {"目标"}, {{"Note", "Memo", "synthetic excerpt"}}};

Object reply(const char *type) {
    Object o(json_object_new(), json_object_unref);
    json_object_set_string_member(o.get(), "type", type);
    json_object_set_object_member(o.get(), "context", context.encode());
    return o;
}
string field(const Object &o, const char *key) {
    return json_object_get_string_member(o.get(), key);
}
GtkWidget *find(GtkWidget *root, const char *name) {
    if (name ? GTK_IS_BUTTON(root) && g_strcmp0(gtk_button_get_label(GTK_BUTTON(root)), name) == 0
             : GTK_IS_TEXT_VIEW(root) && !gtk_text_view_get_editable(GTK_TEXT_VIEW(root)))
        return root;
    for (auto *w = gtk_widget_get_first_child(root); w; w = gtk_widget_get_next_sibling(w))
        if (auto *match = find(w, name))
            return match;
    return nullptr;
}
void click(GtkWidget *root, const char *name) {
    auto *button = find(root, name);
    assert(button && gtk_widget_get_mapped(button) && gtk_widget_is_sensitive(button));
    g_signal_emit_by_name(button, "clicked");
}

void exercise() {
    materials::Store(context).save(sample);
    vector<Object> sent;
    auto channel = make_shared<EvaChannel>(context, [&](JsonObject *o) {
        sent.emplace_back(json_object_ref(o), json_object_unref);
        return true;
    });
    auto *parent = GTK_WINDOW(gtk_window_new());
    gtk_window_present(parent);
    auto *windows = gtk_window_get_toplevels();
    auto count = g_list_model_get_n_items(windows);
    eva_dialogue(parent, channel, "What changed?");
    g_autoptr(GtkWindow) dialog = GTK_WINDOW(g_list_model_get_item(windows, count));
    auto *book = GTK_NOTEBOOK(gtk_window_get_child(dialog));
    auto *ask = gtk_notebook_get_nth_page(book, 0);
    auto *draft = gtk_text_view_get_buffer(GTK_TEXT_VIEW(gtk_window_get_focus(dialog)));
    GtkWidget *page = nullptr;
    for (int i = 0; i < gtk_notebook_get_n_pages(book); ++i) {
        auto *tab = gtk_notebook_get_nth_page(book, i);
        if (g_strcmp0(gtk_notebook_get_tab_label_text(book, tab), "Materials") == 0)
            page = tab;
    }
    assert(page);
    auto open = [&] { gtk_notebook_set_current_page(book, gtk_notebook_page_num(book, page)); };
    assert(sent.size() == 1 && field(sent.back(), "action") == "pause");
    auto mode = reply("conversation_context");
    json_object_set_string_member(mode.get(), "conversation_id", string(32, 'a').c_str());
    json_object_set_boolean_member(mode.get(), "paused", true);
    json_object_set_null_member(mode.get(), "turn_id");
    json_object_set_null_member(mode.get(), "selection_expires_in_ms");
    json_object_set_array_member(mode.get(), "used_turn_ids", json_array_new());
    channel->receive(mode.get());
    open();
    click(page, "Load saved");
    click(page, "Cancel");
    assert(!find(page, "Edit"));
    click(page, "Load saved");
    click(page, "Confirm");
    assert(find(page, "Edit"));
    click(page, "Review materials");
    auto *preview = gtk_text_view_get_buffer(GTK_TEXT_VIEW(find(page, nullptr)));
    GtkTextIter a, b;
    gtk_text_buffer_get_bounds(preview, &a, &b);
    g_autofree char *text = gtk_text_buffer_get_text(preview, &a, &b, true);
    assert(string_view(text).find("What changed?") != string::npos &&
           string_view(text).find(sample.preview()) != string::npos);
    assert(sent.size() == 1);

    auto *once = find(page, "Send once");
    auto prepare = [&] {
        auto before = sent.size();
        click(page, "Prepare locally");
        auto begin = sent.back();
        assert(field(begin, "type") == "workspace_context_begin" && context.matches(begin.get()));
        assert(!gtk_widget_is_sensitive(once));
        g_signal_emit_by_name(once, "clicked");
        auto ack = reply("workspace_context_progress");
        auto packet = field(begin, "packet_id");
        json_object_set_string_member(ack.get(), "packet_id", packet.c_str());
        json_object_set_int_member(ack.get(), "next_index", 0);
        json_object_set_int_member(ack.get(), "received_bytes", 0);
        channel->receive(ack.get());
        assert(field(sent.back(), "type") == "workspace_context_chunk" &&
               field(sent.back(), "text") == sample.encode());
        json_object_set_int_member(ack.get(), "next_index", 1);
        json_object_set_int_member(ack.get(), "received_bytes", sample.encode().size());
        channel->receive(ack.get());
        assert(field(sent.back(), "type") == "workspace_context_review" && !gtk_widget_is_sensitive(once));
        auto receipt = reply("workspace_context_review");
        for (auto *key : {"packet_id", "conversation", "digest"})
            json_object_set_string_member(receipt.get(), key, field(begin, key).c_str());
        json_object_set_string_member(receipt.get(), "review_id", "receipt");
        json_object_set_int_member(receipt.get(), "revision", sample.revision);
        json_object_set_int_member(receipt.get(), "material_count", sample.items.size());
        json_object_set_int_member(receipt.get(), "text_bytes", sample.bytes());
        channel->receive(receipt.get());
        assert(gtk_widget_is_sensitive(once) && sent.size() == before + 3);
        return receipt;
    };
    auto old = prepare();
    gtk_notebook_set_current_page(book, 0);
    assert(field(sent.back(), "type") == "workspace_context_cancel" &&
           field(sent.back(), "packet_id") == field(old, "packet_id"));
    assert(!gtk_text_buffer_get_char_count(preview) && !gtk_text_buffer_get_can_undo(preview));
    channel->receive(old.get());
    click(ask, "Send");
    assert(field(sent.back(), "type") == "dialogue_start" &&
           !json_object_has_member(sent.back().get(), "packet_id"));
    click(ask, "Cancel");
    open();
    click(page, "Review materials");
    prepare();
    gtk_text_buffer_set_text(draft, "New question", -1);
    g_signal_emit_by_name(once, "clicked");
    assert(field(sent.back(), "type") == "workspace_context_cancel");
    click(page, "Review materials");
    auto receipt = prepare();
    auto before = sent.size();
    click(page, "Send once");
    g_signal_emit_by_name(once, "clicked");
    assert(sent.size() == before + 1 && gtk_notebook_get_current_page(book) == 0);
    auto turn = sent.back();
    assert(context.matches(turn.get()) && field(turn, "type") == "dialogue_start_workspace" &&
           field(turn, "text") == "New question" &&
           !json_object_has_member(turn.get(), "approved_selection"));
    for (auto *key : {"packet_id", "review_id", "digest"})
        assert(field(turn, key) == field(receipt, key));
    channel->invalidate();
    gtk_window_destroy(parent);
}
} // namespace

int main() {
    g_autofree char *dir = g_dir_make_tmp("temper-materials-ui-XXXXXX", nullptr);
    if (!dir || !g_setenv("XDG_DATA_HOME", dir, true) || g_strcmp0(dir, g_get_user_data_dir()))
        return 1;
    if (gtk_init_check())
        exercise();
    std::filesystem::remove_all(dir);
}
