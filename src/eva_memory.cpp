#include "eva_memory.hpp"
#include "eva_channel.hpp"
#include "ui.hpp"
#include <algorithm>
#include <string_view>

namespace temper {
namespace {
using namespace std;
using namespace ui;
using Object = shared_ptr<JsonObject>;

JsonNode *member(JsonObject *o, const char *key) {
    return o ? json_object_get_member(o, key) : nullptr;
}
JsonObject *object(JsonNode *n) {
    return n && JSON_NODE_HOLDS_OBJECT(n) ? json_node_get_object(n) : nullptr;
}
string field(JsonObject *o, const char *key) {
    auto *n = member(o, key);
    return n && json_node_get_value_type(n) == G_TYPE_STRING ? json_node_get_string(n) : "";
}
gint64 number(JsonObject *o, const char *key) {
    auto *n = member(o, key);
    return n && json_node_get_value_type(n) == G_TYPE_INT64 ? json_node_get_int(n) : -1;
}
bool absent(JsonObject *o, const char *key) {
    auto *n = member(o, key);
    return !n || JSON_NODE_HOLDS_NULL(n);
}
bool identifier(string_view s) {
    return !s.empty() && s.size() <= 128 && ranges::all_of(s, [](unsigned char c) {
        return g_ascii_isalnum(c) || c == '_' || c == '-' || c == '.' || c == ':';
    });
}
string display(JsonObject *o) {
    g_autoptr(JsonNode) node = json_node_new(JSON_NODE_OBJECT);
    json_node_set_object(node, o);
    g_autofree char *raw = json_to_string(node, true);
    // Show invisible directional controls as escapes, even in a valid value.
    string result;
    for (auto *p = raw; *p; p = g_utf8_next_char(p)) {
        auto c = g_utf8_get_char(p);
        if (c == 0x61c || (c >= 0x200b && c <= 0x200f) || (c >= 0x2028 && c <= 0x202e) ||
            (c >= 0x2060 && c <= 0x206f) || c == 0xfeff)
            result += take(g_strdup_printf("\\u%04x", c));
        else
            result.append(p, g_utf8_next_char(p));
    }
    return result;
}

void put_text(GtkWidget *widget, const string &s) {
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget)), s.c_str(), -1);
}
string text(GtkWidget *widget) {
    auto *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(widget));
    GtkTextIter a, b;
    gtk_text_buffer_get_bounds(buffer, &a, &b);
    return take(gtk_text_buffer_get_text(buffer, &a, &b, true));
}
GtkWidget *document(bool editable) {
    auto *w = gtk_text_view_new();
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(w), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_editable(GTK_TEXT_VIEW(w), editable);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(w), true);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(w), 10);
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(w), 10);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(w), 10);
    return w;
}

// v1 echoes the context and scope but no query or request id. Serialize the
// whole interaction, including cursor navigation, until a matching reply.
enum class Phase { idle, listing, proposing, review, approving, cancelling, closed };
struct Memory {
    shared_ptr<EvaChannel> channel;
    GtkWidget *scope, *query, *list, *next, *form, *meta, *key, *value, *save, *remove;
    GtkWidget *status, *review_page, *hash_label, *details, *approve, *cancel;
    Phase phase = Phase::idle;
    Object entry, pending;
    string digest, last_query;
    gint64 review_id = 0, seen_review = 0, cursor = 0, before = 0;
    bool paused = false;

    bool project() const {
        return gtk_drop_down_get_selected(GTK_DROP_DOWN(scope)) == 1 &&
               !channel->context().project_id.empty();
    }
    bool chosen() const {
        auto index = gtk_drop_down_get_selected(GTK_DROP_DOWN(scope));
        return index == 1 || (index == 2 && !channel->context().project_id.empty());
    }
    JsonObject *scope_object() const {
        auto *o = json_object_new();
        json_object_set_string_member(o, "kind", project() ? "project" : "global");
        if (project())
            json_object_set_string_member(o, "id", channel->context().project_id.c_str());
        return o;
    }
    bool same_scope(JsonObject *o) const {
        auto *received = object(member(o, "scope"));
        g_autoptr(JsonObject) expected = scope_object();
        return received && json_object_equal(expected, received);
    }
    void notice(const string &s) { gtk_label_set_text(GTK_LABEL(status), s.c_str()); }
    void update() {
        bool idle = phase == Phase::idle;
        bool reviewing = phase == Phase::review;
        bool showing = reviewing || phase == Phase::approving || phase == Phase::cancelling;
        visible(form, !showing);
        visible(review_page, showing);
        gtk_widget_set_sensitive(form, idle);
        gtk_widget_set_sensitive(list, chosen());
        gtk_widget_set_sensitive(next, chosen() && cursor &&
                                           last_query == gtk_editable_get_text(GTK_EDITABLE(query)));
        gtk_widget_set_sensitive(key, !entry);
        gtk_widget_set_sensitive(save, chosen() && !paused);
        gtk_widget_set_sensitive(remove, entry != nullptr);
        gtk_widget_set_sensitive(approve, reviewing);
        gtk_widget_set_sensitive(cancel, reviewing);
    }
    void edit(Object row = {}) {
        entry = std::move(row);
        gtk_editable_set_text(GTK_EDITABLE(key), field(entry.get(), "key").c_str());
        put_text(value, field(entry.get(), "value"));
        string summary = "New memory";
        if (entry) {
            summary = "Entry #" + to_string(number(entry.get(), "id")) + "  ·  revision " +
                      to_string(number(entry.get(), "revision"));
            if (!absent(entry.get(), "expires_at"))
                summary += "  ·  expires (Unix ms) " + to_string(number(entry.get(), "expires_at"));
        }
        gtk_label_set_text(GTK_LABEL(meta), summary.c_str());
        gtk_button_set_label(GTK_BUTTON(save), entry ? "Review edit" : "Review creation");
        update();
    }
    void reset(const string &message, bool keep_draft = false) {
        pending.reset();
        review_id = 0;
        digest.clear();
        gtk_label_set_text(GTK_LABEL(hash_label), "");
        put_text(details, "");
        phase = Phase::idle;
        if (keep_draft)
            update();
        else {
            cursor = before = 0;
            edit();
        }
        notice(message);
    }
    void submit(JsonObject *body, const char *type, Phase next_phase, const string &message) {
        if (!channel->active()) {
            json_object_unref(body);
            return;
        }
        json_object_set_string_member(body, "type", type);
        if (next_phase != Phase::cancelling)
            json_object_set_object_member(body, "context", channel->context().encode());
        phase = next_phase;
        update();
        notice(message);
        if (!channel->send(body) && phase != Phase::closed)
            reset("Request could not be sent. Reopen Shared Eva memory.", true);
    }

    void fetch(bool older) {
        if (phase != Phase::idle || !chosen())
            return;
        string filter = gtk_editable_get_text(GTK_EDITABLE(query));
        if (filter.size() > 256)
            return notice("Search text is limited to 256 UTF-8 bytes.");
        if (older && (!cursor || filter != last_query))
            return;
        last_query = filter;
        before = older ? cursor : 0;
        auto *o = json_object_new();
        json_object_set_object_member(o, "scope", scope_object());
        json_object_set_string_member(o, "query", filter.c_str());
        if (before)
            json_object_set_int_member(o, "before_id", before);
        else
            json_object_set_null_member(o, "before_id");
        submit(o, "memory_list", Phase::listing, "Loading memory…");
    }
    void propose(bool deletion) {
        if (phase != Phase::idle || !chosen() || (deletion && !entry) || (!deletion && paused))
            return;
        if (!deletion &&
            gtk_text_buffer_get_char_count(gtk_text_view_get_buffer(GTK_TEXT_VIEW(value))) > 8192)
            return notice("A value must be 1–8192 UTF-8 bytes.");
        string name = gtk_editable_get_text(GTK_EDITABLE(key));
        auto content = deletion ? string() : text(value);
        if (!deletion && (!identifier(name) || (entry && field(entry.get(), "key") != name)))
            return notice("Use 1–128 letters, digits, underscores, hyphens, dots or colons for the key.");
        if (!deletion && (content.empty() || content.size() > 8192))
            return notice("A value must be 1–8192 UTF-8 bytes.");
        pending = Object(json_object_new(), json_object_unref);
        auto *change = pending.get();
        json_object_set_string_member(change, "operation", deletion ? "delete" : "put");
        if (entry)
            json_object_set_int_member(change, "expected_revision", number(entry.get(), "revision"));
        else
            json_object_set_null_member(change, "expected_revision");
        if (deletion) {
            json_object_set_int_member(change, "id", number(entry.get(), "id"));
        } else {
            json_object_set_object_member(change, "scope", scope_object());
            json_object_set_string_member(change, "key", name.c_str());
            json_object_set_string_member(change, "value", content.c_str());
            g_autofree char *id = g_uuid_string_random();
            json_object_set_string_member(change, "source_event_id", id);
            if (entry && !absent(entry.get(), "expires_at"))
                json_object_set_int_member(change, "expires_at", number(entry.get(), "expires_at"));
            else
                json_object_set_null_member(change, "expires_at");
        }
        auto *o = json_object_new();
        json_object_set_object_member(o, "change", json_object_ref(change));
        submit(o, "memory_propose", Phase::proposing, "Waiting for the coordinator’s review…");
    }

    bool proposal_current() const {
        auto *change = pending.get();
        if (!change || !chosen() || (entry && !same_scope(entry.get())))
            return false;
        if (field(change, "operation") == "delete")
            return entry && number(change, "id") == number(entry.get(), "id") &&
                   number(change, "expected_revision") == number(entry.get(), "revision");
        return same_scope(change) && field(change, "key") == gtk_editable_get_text(GTK_EDITABLE(key)) &&
               field(change, "value") == text(value);
    }
    void decide(bool accept) {
        if (phase != Phase::review)
            return;
        if (accept && !proposal_current()) {
            gtk_widget_set_sensitive(approve, false);
            return notice("The original input changed. Cancel this review before continuing.");
        }
        auto *o = json_object_new();
        json_object_set_int_member(o, "review_id", review_id);
        if (accept)
            json_object_set_string_member(o, "digest", digest.c_str());
        submit(o, accept ? "memory_approve" : "memory_cancel", accept ? Phase::approving : Phase::cancelling,
               accept ? "Waiting for commit…" : "Cancelling review…");
    }
    void close() {
        if (phase == Phase::review)
            decide(false);
        phase = Phase::closed;
    }
    void listed(JsonObject *msg) {
        if (!same_scope(msg))
            return;
        auto *rows = member(msg, "entries");
        auto *flag = member(msg, "paused");
        if (!rows || !JSON_NODE_HOLDS_ARRAY(rows) || !flag ||
            json_node_get_value_type(flag) != G_TYPE_BOOLEAN)
            return;
        auto *array = json_node_get_array(rows);
        // The v1 gateway returns exactly one row per page, newest first.
        unsigned n = json_array_get_length(array);
        if (n > 1)
            return;
        gint64 next_id = absent(msg, "next_before_id") ? 0 : number(msg, "next_before_id");
        Object row;
        if (n) {
            auto *e = object(json_array_get_element(array, 0));
            auto id = number(e, "id");
            auto body = field(e, "value");
            if (!e || !same_scope(e) || id <= 0 || (before && id >= before) || (next_id && next_id != id) ||
                number(e, "revision") < 1 || number(e, "revision") == G_MAXINT64 ||
                !identifier(field(e, "key")) || body.empty() || body.size() > 8192 ||
                !identifier(field(e, "source_event_id")) || number(e, "created_at") < 0 ||
                field(e, "consent_status").empty() ||
                (!absent(e, "expires_at") && number(e, "expires_at") < 0))
                return;
            row = Object(json_object_ref(e), json_object_unref);
        } else if (next_id)
            return;
        cursor = next_id;
        paused = json_node_get_boolean(flag);
        phase = Phase::idle;
        edit(std::move(row));
        notice(paused  ? "Memory writes are paused. Existing entries may still be deleted."
               : entry ? "Review an edit or deletion before applying it."
                       : "No matching memories.");
    }

    void reviewed(JsonObject *msg) {
        auto *review = object(member(msg, "review"));
        auto *change = object(member(review, "change"));
        string hash = field(review, "digest");
        if (!review || !change || !pending || json_object_get_size(review) != 4 ||
            !json_object_equal(change, pending.get()) || number(review, "id") <= seen_review ||
            number(review, "generation") < 0 || hash.size() != 64 || !proposal_current() ||
            !ranges::all_of(hash, [](unsigned char c) { return g_ascii_isxdigit(c); }))
            return;
        // Do not allow a floating-point echo of a revision or an ID to match
        // an integer, even on JSON-GLib versions with numeric coercion.
        for (const char *name : {"id", "expected_revision", "expires_at"})
            if (!absent(pending.get(), name) && number(change, name) != number(pending.get(), name))
                return;
        digest = hash;
        // The gateway allocates strictly increasing IDs per coordinator.
        seen_review = review_id = number(review, "id");
        gtk_label_set_text(GTK_LABEL(hash_label), ("Digest  " + digest).c_str());
        string body = field(change, "operation") == "delete" ? "Delete memory"
                      : entry                                ? "Edit memory"
                                                             : "Create memory";
        body += "\n\nSource pane\n" + display(object(member(msg, "context")));
        if (entry)
            body += "\n\nCurrent entry\n" + display(entry.get());
        body += "\n\nExact coordinator review\n" + display(review);
        put_text(details, body);
        phase = Phase::review;
        update();
        notice("Check the scope, full change and digest. Nothing has been applied.");
        gtk_widget_grab_focus(cancel);
    }

    void receive(JsonObject *msg) {
        if (phase == Phase::idle || phase == Phase::closed || !msg)
            return;
        if (!channel->active())
            return;
        auto type = field(msg, "type");
        if (type == "memory_result") {
            if (phase == Phase::review)
                return;
            auto result = field(msg, "status");
            if (!identifier(result))
                return;
            if (absent(msg, "review_id")) {
                if (!result.starts_with("memory_") && result != "stale_context")
                    return;
                return reset("Memory request failed · " + result, phase == Phase::proposing);
            }
            if (number(msg, "review_id") != review_id || !review_id)
                return;
            if (phase == Phase::approving && result == "committed")
                reset("Memory change committed. List to refresh.");
            else if (phase == Phase::cancelling && result == "cancelled")
                reset("Change cancelled.", true);
            return;
        }
        if (!object(member(msg, "context")) || !channel->context().matches(msg))
            return;
        if (phase == Phase::listing && type == "memory_list")
            listed(msg);
        else if (phase == Phase::proposing && type == "memory_review")
            reviewed(msg);
    }
};
} // namespace

void eva_memory(GtkWindow *parent, std::shared_ptr<EvaChannel> channel) {
    using namespace ui;
    if (!channel || !channel->active())
        return;
    // A list page has no request identifier. One dialog owns this stream.
    const char *marker = "temper-eva-memory";
    auto *windows = gtk_window_get_toplevels();
    for (guint i = 0; i < g_list_model_get_n_items(windows); ++i) {
        g_autoptr(GtkWindow) other = GTK_WINDOW(g_list_model_get_item(windows, i));
        auto *owner = g_object_get_data(G_OBJECT(other), marker);
        if (!owner || gtk_window_get_transient_for(other) != parent)
            continue;
        if (owner == channel.get()) {
            gtk_window_present(other);
            return;
        }
        gtk_window_destroy(other);
        break;
    }

    auto m = make_shared<Memory>();
    m->channel = std::move(channel);
    auto *root = pad(column(12), 16);
    auto *window = dialog(parent, "Shared Eva memory", 680, 540, root);
    g_object_set_data(G_OBJECT(window), marker, m->channel.get());
    auto *form = m->form = add(root, expand(column(10), true));
    auto *scope_row = add(form, row());
    add(scope_row, label("Scope"));
    auto project_id = m->channel->context().project_id;
    string project_label = "Current project · " + project_id;
    const char *scopes[] = {"Choose a scope", project_id.empty() ? "Global" : project_label.c_str(),
                            project_id.empty() ? nullptr : "Global", nullptr};
    m->scope = add(scope_row, expand(gtk_drop_down_new_from_strings(scopes)));
    if (!project_id.empty())
        gtk_drop_down_set_selected(GTK_DROP_DOWN(m->scope), 1);

    auto *search = add(form, row());
    m->query = add(search, expand(gtk_entry_new()));
    gtk_entry_set_placeholder_text(GTK_ENTRY(m->query), "Search keys or values");
    gtk_entry_set_max_length(GTK_ENTRY(m->query), 256);
    m->list = add(search, button("List", [m] { m->fetch(false); }, "Read the newest match"));
    m->next = add(search, button("Next", [m] { m->fetch(true); }, "Read the next older match"));
    add(search, button("New entry", [m] {
            if (m->phase == Phase::idle) {
                m->edit();
                gtk_widget_grab_focus(m->key);
            }
        }));
    m->meta = add(form, label("", "dim-label"));
    auto *key_row = add(form, row());
    add(key_row, label("Key"));
    m->key = add(key_row, expand(gtk_entry_new()));
    gtk_entry_set_placeholder_text(GTK_ENTRY(m->key), "e.g. editor.theme");
    add(form, label("Value · up to 8192 UTF-8 bytes"));
    m->value = document(true);
    add(form, scroll(m->value));
    auto *actions = add(form, row());
    m->save = add(actions, styled(button("Review creation", [m] { m->propose(false); }), "suggested-action"));
    m->remove = add(actions, button("Review deletion", [m] { m->propose(true); }));

    auto *review = m->review_page = add(root, expand(column(10), true));
    add(review, label("Review the exact change", "title-3"));
    m->hash_label = add(review, label("", "monospace"));
    gtk_label_set_ellipsize(GTK_LABEL(m->hash_label), PANGO_ELLIPSIZE_NONE);
    gtk_label_set_wrap(GTK_LABEL(m->hash_label), true);
    gtk_label_set_wrap_mode(GTK_LABEL(m->hash_label), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_selectable(GTK_LABEL(m->hash_label), true);
    m->details = document(false);
    add(review, scroll(m->details));
    auto *choices = add(review, row());
    m->cancel = add(choices, button("Cancel change", [m] { m->decide(false); }));
    m->approve = add(choices, button("Approve this change", [m] { m->decide(true); }));
    m->status = add(root, label(""));
    gtk_label_set_ellipsize(GTK_LABEL(m->status), PANGO_ELLIPSIZE_NONE);
    gtk_label_set_wrap(GTK_LABEL(m->status), true);
    gtk_label_set_selectable(GTK_LABEL(m->status), true);
    connect(m->query, "activate", [m] { m->fetch(false); });
    connect(m->query, "changed", [m] { m->update(); });
    g_signal_connect_data(
        m->scope, "notify::selected", G_CALLBACK(+[](GObject *, GParamSpec *, gpointer data) {
            auto m = *static_cast<shared_ptr<Memory> *>(data);
            if (m->phase != Phase::idle)
                return;
            m->paused = false;
            gtk_editable_set_text(GTK_EDITABLE(m->query), "");
            m->reset("List matching memories or create a new entry.");
        }),
        new shared_ptr<Memory>(m),
        [](gpointer data, GClosure *) { delete static_cast<shared_ptr<Memory> *>(data); }, G_CONNECT_DEFAULT);
    connect(GTK_WIDGET(window), "unmap", [m] { m->close(); });
    m->channel->listen(window, [weak = weak_ptr(m)](JsonObject *message) {
        if (auto panel = weak.lock())
            panel->receive(message);
    });
    m->edit();
    m->notice(project_id.empty() ? "No project is assigned. Choose Global to manage shared memories."
                                 : "List matching memories or create a new entry.");
    gtk_window_present(window);
}
} // namespace temper
