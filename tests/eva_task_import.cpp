#include "eva_dialogue.hpp"
#include "eva_materials.hpp"
#include <cassert>
#include <filesystem>
#include <stdexcept>

namespace {
using namespace std;
using namespace temper;
using namespace temper::materials;
using Object = shared_ptr<JsonObject>;
const EvaContext scope{"host", "pane", "project", 7};
const Packet sample{"project",
                    "local-task",
                    3,
                    {"Review changes"},
                    {{"Log", "Check 2", "部分日志", true}, {"Diff", "Worktree", "+added"}}};

void codec() {
    auto wire = sample.encode();
    assert(Packet::decode(wire, sample.project) == sample);
    assert(sample.preview().find("Log · Partial") != string::npos);
    assert(sample.preview().find("Diff · Partial") == string::npos);
    wire.replace(wire.find("true"), 4, "1");
    try {
        Packet::decode(wire, sample.project);
        assert(false);
    } catch (const runtime_error &) {
    }
}

string text(GtkTextBuffer *buffer) {
    GtkTextIter a, b;
    gtk_text_buffer_get_bounds(buffer, &a, &b);
    g_autofree char *value = gtk_text_buffer_get_text(buffer, &a, &b, true);
    return value;
}

GtkWidget *find(GtkWidget *w, GType type, string_view value) {
    if (!gtk_widget_get_mapped(w))
        return nullptr;
    if (g_type_is_a(G_OBJECT_TYPE(w), type)) {
        if (GTK_IS_TEXT_VIEW(w) && (!value.empty() || gtk_text_view_get_editable(GTK_TEXT_VIEW(w))) &&
            text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(w))).find(value) != string::npos)
            return w;
        if (GTK_IS_LABEL(w) && string_view(gtk_label_get_text(GTK_LABEL(w))).find(value) != string_view::npos)
            return w;
        if (GTK_IS_BUTTON(w) && gtk_button_get_label(GTK_BUTTON(w)) &&
            gtk_button_get_label(GTK_BUTTON(w)) == value)
            return w;
    }
    for (auto *child = gtk_widget_get_first_child(w); child; child = gtk_widget_get_next_sibling(child))
        if (auto *hit = find(child, type, value))
            return hit;
    return nullptr;
}

void exercise() {
    auto *parent = GTK_WINDOW(gtk_window_new());
    gtk_window_present(parent);
    auto *windows = gtk_window_get_toplevels();
    auto count = g_list_model_get_n_items(windows);
    vector<Object> sent;
    auto send = [&](JsonObject *o) {
        sent.emplace_back(json_object_ref(o), json_object_unref);
        return true;
    };
    auto channel = make_shared<EvaChannel>(scope, send);
    auto legacy = make_shared<EvaChannel>(scope, send, false);
    auto closed = make_shared<EvaChannel>(scope, send);
    closed->invalidate();
    assert(!eva_dialogue_materials(parent, legacy, sample));
    assert(!eva_dialogue_materials(parent, closed, sample));
    assert(!eva_dialogue_materials(parent, nullptr, sample));
    auto rejects = [&](auto change) {
        auto draft = sample;
        change(draft);
        assert(!eva_dialogue_materials(parent, channel, draft));
    };
    rejects([](Packet &p) { p.project = "other"; });
    rejects([](Packet &p) { p.conversation.clear(); });
    rejects([](Packet &p) {
        p.notes = {};
        p.items.clear();
    });
    rejects([](Packet &p) { p.items[0].text = "\x1b[31m"; });
    rejects([](Packet &p) { p.items[0].text.assign(max_bytes, 'x'); });
    rejects([](Packet &p) { p.items.resize(max_items + 1, p.items.front()); });
    assert(sent.empty() && g_list_model_get_n_items(windows) == count);

    auto draft = sample;
    assert(eva_dialogue_materials(parent, channel, draft));
    draft.items.clear();
    g_autoptr(GtkWindow) dialog = GTK_WINDOW(g_list_model_get_item(windows, count));
    auto *book = GTK_NOTEBOOK(gtk_window_get_child(dialog));
    auto *page = gtk_notebook_get_nth_page(book, gtk_notebook_get_current_page(book));
    assert(!g_strcmp0(gtk_notebook_get_tab_label_text(book, page), "Materials"));
    assert(find(page, GTK_TYPE_LABEL, "Log · Partial") && find(page, GTK_TYPE_LABEL, "Worktree"));
    assert(find(page, GTK_TYPE_TEXT_VIEW, "Review changes"));
    auto click = [&](const char *name) {
        auto *button = find(page, GTK_TYPE_BUTTON, name);
        assert(button && gtk_widget_is_sensitive(button));
        g_signal_emit_by_name(button, "clicked");
    };
    auto field = [&](const char *key) {
        return string(json_object_get_string_member(sent.back().get(), key));
    };
    assert(sent.size() == 1 && field("type") == "conversation_control" && field("action") == "pause");
    assert(json_object_get_size(sent[0].get()) == 3 && scope.matches(sent[0].get()));
    g_autoptr(JsonObject) mode = json_object_new();
    json_object_set_string_member(mode, "type", "conversation_context");
    json_object_set_object_member(mode, "context", scope.encode());
    json_object_set_string_member(mode, "conversation_id", string(32, 'a').c_str());
    json_object_set_boolean_member(mode, "paused", true);
    json_object_set_null_member(mode, "turn_id");
    json_object_set_null_member(mode, "selection_expires_in_ms");
    json_object_set_array_member(mode, "used_turn_ids", json_array_new());
    channel->receive(mode);

    click("Edit");
    auto *editor = GTK_TEXT_VIEW(find(page, GTK_TYPE_TEXT_VIEW, "部分日志"));
    assert(editor && gtk_text_view_get_editable(editor));
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(editor), "edited log", -1);
    click("Use in draft");
    assert(find(page, GTK_TYPE_LABEL, "Log · Partial"));
    gtk_notebook_set_current_page(book, 0);
    auto *ask = gtk_notebook_get_nth_page(book, 0);
    auto *question = GTK_TEXT_VIEW(find(ask, GTK_TYPE_TEXT_VIEW, ""));
    assert(question);
    auto *buffer = gtk_text_view_get_buffer(question);
    assert(text(buffer).empty());
    gtk_text_buffer_set_text(buffer, "My unsent question", -1);
    assert(!eva_dialogue_materials(parent, channel, sample));
    assert(text(buffer) == "My unsent question" && gtk_notebook_get_current_page(book) == 0);
    gtk_notebook_set_current_page(book, gtk_notebook_page_num(book, page));
    click("Review materials");
    auto edited = sample;
    ++edited.revision;
    edited.items[0].text = "edited log";
    assert(find(page, GTK_TYPE_TEXT_VIEW, edited.preview()));
    assert(sent.size() == 1 && !gtk_widget_is_sensitive(find(page, GTK_TYPE_BUTTON, "Send once")));
    click("Prepare locally");
    assert(sent.size() == 2 && field("type") == "workspace_context_begin");
    auto id = field("packet_id");
    g_autoptr(JsonObject) ack = json_object_new();
    json_object_set_string_member(ack, "type", "workspace_context_progress");
    json_object_set_object_member(ack, "context", scope.encode());
    json_object_set_string_member(ack, "packet_id", id.c_str());
    json_object_set_int_member(ack, "next_index", 0);
    json_object_set_int_member(ack, "received_bytes", 0);
    channel->receive(ack);
    assert(sent.size() == 3 && field("type") == "workspace_context_chunk" &&
           field("text") == edited.encode());
    click("Back to edit");
    assert(sent.size() == 4 && field("type") == "workspace_context_cancel");
    channel->invalidate();
    gtk_window_destroy(parent);
}
} // namespace

int main() {
    g_autofree char *tmp = g_dir_make_tmp("temper-task-import-XXXXXX", nullptr);
    assert(tmp && g_setenv("XDG_DATA_HOME", tmp, true) && !g_strcmp0(tmp, g_get_user_data_dir()));
    codec();
    if (gtk_init_check())
        exercise();
    assert(!filesystem::exists(filesystem::path(tmp) / "temper/materials"));
    filesystem::remove_all(tmp);
}
