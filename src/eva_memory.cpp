#include "eva_memory.hpp"
#include "eva_channel.hpp"
#include "ui.hpp"
#include <algorithm>
#include <charconv>
#include <map>
#include <optional>
#include <set>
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
bool identifier(string_view s, size_t max = 128) {
    return !s.empty() && s.size() <= max && ranges::all_of(s, [](unsigned char c) {
        return g_ascii_isalnum(c) || c == '_' || c == '-' || c == '.' || c == ':';
    });
}
bool valid_digest(const string &s) {
    return s.size() == 64 && ranges::all_of(s, [](unsigned char c) { return g_ascii_isxdigit(c); });
}
constexpr string_view kinds[] = {"note", "preference", "project_knowledge", "experience", "procedure"};
unsigned kind_index(JsonObject *metadata) {
    auto name = field(metadata, "kind");
    return ranges::find(kinds, name) - begin(kinds);
}
bool valid_metadata(JsonObject *m) {
    auto origin = field(m, "origin");
    auto *refs = member(m, "source_refs");
    if (kind_index(m) >= size(kinds) || (origin != "user" && origin != "eva_suggestion") || !refs ||
        !JSON_NODE_HOLDS_ARRAY(refs) || (!absent(m, "updated_at") && number(m, "updated_at") < 0))
        return false;
    auto *items = json_node_get_array(refs);
    if (json_array_get_length(items) > 8)
        return false;
    for (unsigned i = 0; i < json_array_get_length(items); ++i) {
        auto *ref = json_array_get_element(items, i);
        if (json_node_get_value_type(ref) != G_TYPE_STRING || !identifier(json_node_get_string(ref), 192))
            return false;
    }
    if (absent(m, "confidence"))
        return true;
    auto *c = object(member(m, "confidence"));
    auto score = number(c, "permille"), effective = number(c, "effective_permille");
    return score >= 0 && score <= 1000 && number(c, "assessed_at") >= 0 &&
           (absent(c, "half_life_ms") || number(c, "half_life_ms") > 0) &&
           (absent(c, "effective_permille") || (effective >= 0 && effective <= score));
}
// The service uses these same canonical names for its scope cursor. An
// unrecognised scope must never fall through to Global.
string scope_key(JsonObject *o) {
    auto kind = field(o, "kind");
    if (kind == "global" && json_object_get_size(o) == 1)
        return kind;
    auto id = field(o, "id");
    if ((kind == "project" || kind == "task") && identifier(id) && json_object_get_size(o) == 2)
        return kind + ":" + id;
    return {};
}
JsonObject *make_scope(const string &name) {
    auto *o = json_object_new();
    auto split = name.find(':');
    json_object_set_string_member(o, "kind", name.substr(0, split).c_str());
    if (split != string::npos)
        json_object_set_string_member(o, "id", name.substr(split + 1).c_str());
    return o;
}
optional<gint64> decimal(string_view text, gint64 limit) {
    gint64 n{};
    auto end = text.data() + text.size();
    auto [p, error] = from_chars(text.data(), end, n);
    if (text.empty() || text.front() == '-' || error != errc{} || p != end || n < 0 || n > limit)
        return nullopt;
    return n;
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
enum class Phase {
    idle,
    draining,
    listing,
    proposing,
    review,
    approving,
    cancelling,
    discovering,
    requesting_scope,
    scope_review,
    granting,
    pause_review,
    pausing,
    closed
};

bool memory_error(const string &status) {
    return status.starts_with("memory_") || status == "stale_context" || status.starts_with("scope_") ||
           status == "management_scope_limit" || status == "random_unavailable";
}
string scope_digest(const string &scope) {
    return take(g_compute_checksum_for_string(G_CHECKSUM_SHA256, scope.data(), scope.size()));
}
// Only the response shape survives a close. Match the negotiated variant and
// scope without retaining any search text, archive name, draft or review body.
struct Receipt {
    string type, status = {}, scope = {};
    gint64 review = 0;

    bool matches(const EvaChannel &channel, JsonObject *msg) const {
        auto incoming = field(msg, "type");
        if (!msg || (member(msg, "context") && !channel.context().matches(msg)))
            return false;
        if (incoming == "operation_error") {
            auto op = field(msg, "operation");
            return (op.starts_with("memory_") || op == "privacy") && identifier(field(msg, "reason"));
        }
        if (incoming == "memory_result") {
            auto result = field(msg, "status");
            if (absent(msg, "review_id") && identifier(result) && memory_error(result))
                return true;
            return type == incoming && result == status &&
                   (review ? number(msg, "review_id") == review : absent(msg, "review_id"));
        }
        if (incoming != type || (type != "memory_scopes" && !channel.context().matches(msg)))
            return false;
        return scope.empty() || scope == scope_digest(scope_key(object(member(msg, "scope"))));
    }
};

auto &closed_requests() {
    static map<weak_ptr<EvaChannel>, Receipt, owner_less<>> requests;
    erase_if(requests, [](const auto &item) {
        auto channel = item.first.lock();
        return !channel || !channel->active();
    });
    return requests;
}

struct Memory {
    shared_ptr<EvaChannel> channel;
    GtkWidget *scope, *query, *list, *next, *form, *meta, *key, *value, *save, *remove;
    GtkWidget *status, *review_page, *hash_label, *details, *approve, *cancel;
    GtkWidget *kind, *metadata_box, *metadata_text, *score, *days, *assess, *wipe, *pause;
    GtkWidget *archives, *more, *request, *archive_kind, *archive_id;
    Phase phase = Phase::idle;
    Receipt retired;
    Object entry, metadata, pending;
    vector<string> scopes{""}, discovered;
    set<string> seen_scope_reviews;
    string digest, last_query, requested_kind, requested_scope, scope_review_id, after, next_after;
    gint64 review_id = 0, seen_review = 0, cursor = 0, before = 0;
    bool paused = false;

    string selected() const {
        auto i = gtk_drop_down_get_selected(GTK_DROP_DOWN(scope));
        return i < scopes.size() ? scopes[i] : "";
    }
    bool chosen() const { return !selected().empty(); }
    void add_scope(const string &name, const string &caption) {
        scopes.push_back(name);
        auto *model = gtk_drop_down_get_model(GTK_DROP_DOWN(scope));
        gtk_string_list_append(GTK_STRING_LIST(model), caption.c_str());
    }
    string selected_kind() const {
        auto i = gtk_drop_down_get_selected(GTK_DROP_DOWN(kind));
        return i < size(kinds) ? string(kinds[i]) : "";
    }
    bool same_scope(JsonObject *o) const {
        return chosen() && scope_key(object(member(o, "scope"))) == selected();
    }
    void notice(const string &s) { gtk_label_set_text(GTK_LABEL(status), s.c_str()); }
    void update() {
        bool idle = phase == Phase::idle;
        bool reviewing =
            phase == Phase::review || phase == Phase::scope_review || phase == Phase::pause_review;
        bool showing = reviewing || phase == Phase::approving || phase == Phase::cancelling ||
                       phase == Phase::granting || phase == Phase::pausing;
        visible(form, !showing);
        visible(review_page, showing);
        gtk_widget_set_sensitive(form, idle);
        gtk_widget_set_sensitive(list, chosen());
        gtk_widget_set_sensitive(next, chosen() && cursor &&
                                           last_query == gtk_editable_get_text(GTK_EDITABLE(query)));
        gtk_widget_set_sensitive(key, !entry);
        gtk_widget_set_sensitive(save, chosen() && !paused && (!entry || metadata || !channel->extended()));
        gtk_widget_set_sensitive(remove, entry != nullptr);
        gtk_widget_set_sensitive(wipe, chosen());
        gtk_widget_set_sensitive(assess, entry && metadata && !paused && channel->extended());
        gtk_widget_set_sensitive(more, !next_after.empty());
        gtk_widget_set_sensitive(request, !discovered.empty());
        gtk_button_set_label(GTK_BUTTON(pause), paused ? "Resume all writes…" : "Pause all writes…");
        gtk_widget_set_sensitive(approve, reviewing);
        gtk_widget_set_sensitive(cancel, reviewing);
    }
    void edit(Object row = {}, Object info = {}) {
        entry = std::move(row);
        metadata = std::move(info);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(kind), metadata ? kind_index(metadata.get()) : 0);
        gtk_editable_set_text(GTK_EDITABLE(score), "");
        gtk_editable_set_text(GTK_EDITABLE(days), "");
        visible(metadata_box, entry != nullptr);
        gtk_expander_set_expanded(GTK_EXPANDER(metadata_box), false);
        gtk_editable_set_text(GTK_EDITABLE(key), field(entry.get(), "key").c_str());
        put_text(value, field(entry.get(), "value"));
        string summary = "New memory";
        string provenance;
        if (entry) {
            summary = "Entry #" + to_string(number(entry.get(), "id")) + "  ·  revision " +
                      to_string(number(entry.get(), "revision"));
            if (!absent(entry.get(), "expires_at")) {
                auto expiry = number(entry.get(), "expires_at");
                summary += expiry <= g_get_real_time() / 1000 ? "  ·  expired" : "  ·  expiring";
                provenance += "Expires (Unix ms)  " + to_string(expiry) + "\n";
            }
            provenance += "Created (Unix ms)  " + to_string(number(entry.get(), "created_at")) +
                          "\nSource event  " + field(entry.get(), "source_event_id") + "  ·  consent  " +
                          field(entry.get(), "consent_status");
            if (metadata)
                provenance += "\n" + display(metadata.get());
            else if (channel->extended())
                provenance += "\nMetadata unavailable. Reload before editing.";
        }
        gtk_label_set_text(GTK_LABEL(metadata_text), provenance.c_str());
        gtk_label_set_text(GTK_LABEL(meta), summary.c_str());
        gtk_button_set_label(GTK_BUTTON(save), entry ? "Review edit" : "Review creation");
        update();
    }
    void reset(const string &message, bool keep_draft = false) {
        pending.reset();
        requested_kind.clear();
        requested_scope.clear();
        scope_review_id.clear();
        review_id = 0;
        digest.clear();
        gtk_label_set_text(GTK_LABEL(hash_label), "");
        gtk_button_set_label(GTK_BUTTON(approve), "Approve this change");
        put_text(details, "");
        phase = Phase::idle;
        if (keep_draft && (!entry || same_scope(entry.get())))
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
        if (next_phase != Phase::cancelling && next_phase != Phase::discovering &&
            next_phase != Phase::pausing)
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
        requested_scope = selected();
        json_object_set_object_member(o, "scope", make_scope(requested_scope));
        json_object_set_string_member(o, "query", filter.c_str());
        if (before)
            json_object_set_int_member(o, "before_id", before);
        else
            json_object_set_null_member(o, "before_id");
        submit(o, "memory_list", Phase::listing, "Loading memory…");
    }
    void propose(bool deletion) {
        if (phase != Phase::idle || !chosen() || (entry && !same_scope(entry.get())) ||
            (deletion && !entry) || (!deletion && (paused || (entry && !metadata && channel->extended()))))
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
        requested_kind.clear();
        if (!deletion && channel->extended()) {
            auto choice = selected_kind();
            if (choice.empty())
                return notice("Choose a valid memory kind.");
            if (choice != "note" || (metadata && field(metadata.get(), "kind") != "note"))
                requested_kind = choice;
        }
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
            json_object_set_object_member(change, "scope", make_scope(selected()));
            json_object_set_string_member(change, "key", name.c_str());
            json_object_set_string_member(change, "value", content.c_str());
            g_autofree char *id = g_uuid_string_random();
            json_object_set_string_member(change, "source_event_id", id);
            if (entry && !absent(entry.get(), "expires_at"))
                json_object_set_int_member(change, "expires_at", number(entry.get(), "expires_at"));
            else
                json_object_set_null_member(change, "expires_at");
        }
        request_change();
    }
    Object assessment() const {
        if (!channel->extended() || !entry || !metadata || paused || !same_scope(entry.get()))
            return {};
        string_view value = gtk_editable_get_text(GTK_EDITABLE(score));
        string_view interval = gtk_editable_get_text(GTK_EDITABLE(days));
        auto change = Object(json_object_new(), json_object_unref);
        json_object_set_string_member(change.get(), "operation", "set_confidence");
        json_object_set_int_member(change.get(), "id", number(entry.get(), "id"));
        json_object_set_int_member(change.get(), "expected_revision", number(entry.get(), "revision"));
        if (value.empty() && interval.empty()) {
            json_object_set_null_member(change.get(), "confidence_permille");
            return change;
        }
        auto n = decimal(value, 1000);
        if (!n)
            return {};
        json_object_set_int_member(change.get(), "confidence_permille", *n);
        if (!interval.empty()) {
            constexpr gint64 day = 86400000;
            auto d = decimal(interval, G_MAXINT64 / day);
            if (!d || !*d)
                return {};
            json_object_set_int_member(change.get(), "half_life_ms", *d * day);
        }
        return change;
    }
    void confidence() {
        if (phase != Phase::idle)
            return;
        pending = assessment();
        if (!pending)
            return notice("Choose a score from 0 to 1000 and optionally a positive whole number of days.");
        request_change();
    }
    void clear_scope() {
        if (phase != Phase::idle || !chosen())
            return;
        pending = Object(json_object_new(), json_object_unref);
        json_object_set_string_member(pending.get(), "operation", "clear");
        json_object_set_object_member(pending.get(), "scope", make_scope(selected()));
        request_change();
    }
    void request_change() {
        auto *o = json_object_new();
        json_object_set_object_member(o, "change", json_object_ref(pending.get()));
        if (!requested_kind.empty())
            json_object_set_string_member(o, "kind", requested_kind.c_str());
        submit(o, requested_kind.empty() ? "memory_propose" : "memory_propose_typed", Phase::proposing,
               "Waiting for the coordinator’s review…");
    }

    bool proposal_current() const {
        auto *change = pending.get();
        if (!change || !chosen() || (entry && !same_scope(entry.get())))
            return false;
        auto op = field(change, "operation");
        if (op == "clear")
            return same_scope(change);
        if (op == "set_confidence") {
            auto now = assessment();
            return now && json_object_equal(now.get(), change);
        }
        if (op == "delete")
            return entry && number(change, "id") == number(entry.get(), "id") &&
                   number(change, "expected_revision") == number(entry.get(), "revision");
        return op == "put" && same_scope(change) &&
               (!channel->extended() ||
                selected_kind() == (requested_kind.empty() ? "note" : requested_kind)) &&
               field(change, "key") == gtk_editable_get_text(GTK_EDITABLE(key)) &&
               field(change, "value") == text(value);
    }
    void show_review(Phase next_phase, const string &body, const string &hint, const char *action) {
        visible(hash_label, !digest.empty());
        gtk_label_set_text(GTK_LABEL(hash_label), ("Digest  " + digest).c_str());
        gtk_button_set_label(GTK_BUTTON(approve), action);
        put_text(details, body);
        phase = next_phase;
        update();
        notice(hint);
        gtk_widget_grab_focus(cancel);
    }
    void review_pause() {
        if (phase != Phase::idle)
            return;
        string effect = paused ? "Resume memory writes for all hosts and scopes?"
                               : "Pause memory writes for all hosts and scopes?";
        effect += "\n\nThis changes the shared coordinator and invalidates outstanding memory reviews. "
                  "Existing entries remain available for management, deletion and clearing.";
        show_review(Phase::pause_review, effect, "This setting applies beyond this pane and project.",
                    paused ? "Resume memory writes" : "Pause memory writes");
    }
    void discover(bool next_page) {
        if (phase != Phase::idle || (next_page && next_after.empty()))
            return;
        after = next_page ? next_after : "";
        auto *o = json_object_new();
        if (after.empty())
            json_object_set_null_member(o, "after");
        else
            json_object_set_string_member(o, "after", after.c_str());
        submit(o, "memory_scopes", Phase::discovering, "Looking up stored scope names…");
    }
    void discovered_page(JsonObject *msg) {
        auto *items = member(msg, "scopes");
        if (!items || !JSON_NODE_HOLDS_ARRAY(items))
            return;
        auto *rows = json_node_get_array(items);
        if (json_array_get_length(rows) > 16)
            return;
        vector<string> page;
        auto previous = after;
        for (unsigned i = 0; i < json_array_get_length(rows); ++i) {
            auto name = scope_key(object(json_array_get_element(rows, i)));
            if (name.empty() || name <= previous)
                return;
            previous = name;
            if (ranges::find(scopes, name) == scopes.end())
                page.push_back(name);
        }
        if (!absent(msg, "next_after") && (previous == after || field(msg, "next_after") != previous))
            return;
        next_after = field(msg, "next_after");
        discovered = std::move(page);
        g_autoptr(GtkStringList) labels = gtk_string_list_new(nullptr);
        for (auto &item : discovered)
            gtk_string_list_append(labels, item.c_str());
        gtk_drop_down_set_model(GTK_DROP_DOWN(archives), G_LIST_MODEL(labels));
        if (!discovered.empty())
            gtk_drop_down_set_selected(GTK_DROP_DOWN(archives), 0);
        reset(discovered.empty() ? "No additional scopes on this page."
                                 : "Choose a scope to review management access. No entries were read.",
              true);
    }
    void request_access(bool typed) {
        if (phase != Phase::idle)
            return;
        string name;
        if (typed) {
            string id = gtk_editable_get_text(GTK_EDITABLE(archive_id));
            auto i = gtk_drop_down_get_selected(GTK_DROP_DOWN(archive_kind));
            if (!identifier(id) || i > 1)
                return notice("Enter the exact project or task identifier.");
            name = (i == 0 ? "project:" : "task:") + id;
        } else {
            auto i = gtk_drop_down_get_selected(GTK_DROP_DOWN(archives));
            if (i >= discovered.size())
                return;
            name = discovered[i];
        }
        if (ranges::find(scopes, name) != scopes.end())
            return notice("This scope is already available in the Scope menu.");
        requested_scope = name;
        auto *o = json_object_new();
        json_object_set_object_member(o, "scope", make_scope(name));
        submit(o, "memory_scope_review_requested", Phase::requesting_scope, "Requesting a scope review…");
    }
    void access_review(JsonObject *msg) {
        auto id = field(msg, "review_id");
        if (scope_key(object(member(msg, "scope"))) != requested_scope || !identifier(id) ||
            !valid_digest(field(msg, "digest")) || !seen_scope_reviews.insert(id).second)
            return;
        scope_review_id = id;
        digest = field(msg, "digest");
        show_review(Phase::scope_review,
                    "Manage " + requested_scope +
                        "\n\nAllow this context to list and propose changes in this scope. "
                        "Memory changes still require separate approval. This does not grant model access "
                        "or take over a task.\n\n" +
                        display(msg),
                    "Check the context, scope and digest.", "Approve management access");
    }
    void decide(bool accept) {
        if (phase == Phase::scope_review || phase == Phase::pause_review) {
            // There is no wire cancellation for scope reviews. Their string
            // identifiers must never be used as numeric memory review IDs.
            if (!accept)
                return reset("Cancelled. No change requested.", true);
            auto *o = json_object_new();
            if (phase == Phase::pause_review) {
                json_object_set_boolean_member(o, "paused", !paused);
                return submit(o, "memory_pause", Phase::pausing, "Waiting for the coordinator…");
            }
            json_object_set_string_member(o, "review_id", scope_review_id.c_str());
            json_object_set_string_member(o, "digest", digest.c_str());
            return submit(o, "memory_scope_approve", Phase::granting, "Waiting for management access…");
        }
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
    Receipt outstanding() const {
        switch (phase) {
        case Phase::draining:
            return retired;
        case Phase::listing:
            return {channel->extended() ? "memory_list_with_metadata" : "memory_list",
                    {},
                    scope_digest(requested_scope)};
        case Phase::discovering:
            return {"memory_scopes"};
        case Phase::requesting_scope:
            return {"memory_scope_review", {}, scope_digest(requested_scope)};
        case Phase::proposing:
            return {requested_kind.empty() ? "memory_review" : "memory_typed_review"};
        case Phase::approving:
        case Phase::cancelling:
            return {"memory_result", phase == Phase::approving ? "committed" : "cancelled", {}, review_id};
        case Phase::granting:
            return {"memory_result", "management_scope_granted_not_model_access"};
        case Phase::pausing:
            return {"memory_result", paused ? "resumed" : "paused"};
        default:
            return {};
        }
    }
    void close() {
        if (phase == Phase::review)
            decide(false);
        if (channel->active()) {
            if (auto old = outstanding(); !old.type.empty())
                closed_requests().insert_or_assign(channel, std::move(old));
        }
        phase = Phase::closed;
    }
    bool valid_entry(JsonObject *e) const {
        auto body = field(e, "value");
        return e && same_scope(e) && number(e, "id") > 0 && number(e, "revision") >= 1 &&
               number(e, "revision") != G_MAXINT64 && identifier(field(e, "key")) && !body.empty() &&
               body.size() <= 8192 && identifier(field(e, "source_event_id")) &&
               number(e, "created_at") >= 0 && identifier(field(e, "consent_status")) &&
               (absent(e, "expires_at") || number(e, "expires_at") >= 0);
    }
    void listed(JsonObject *msg) {
        if (!same_scope(msg) || requested_scope != selected())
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
        Object row, info;
        if (n) {
            auto *e = object(json_array_get_element(array, 0));
            if (channel->extended()) {
                if (!absent(e, "metadata")) {
                    auto *m = object(member(e, "metadata"));
                    if (!valid_metadata(m))
                        return;
                    info = Object(json_object_ref(m), json_object_unref);
                }
                e = object(member(e, "entry"));
            }
            auto id = number(e, "id");
            if (!valid_entry(e) || (before && id >= before) || (next_id && next_id != id))
                return;
            row = Object(json_object_ref(e), json_object_unref);
        } else if (next_id)
            return;
        cursor = next_id;
        paused = json_node_get_boolean(flag);
        phase = Phase::idle;
        requested_scope.clear();
        edit(std::move(row), std::move(info));
        notice(paused ? "Memory writes are paused. You can still delete entries or clear a scope."
               : entry && channel->extended() && !metadata ? "Reload to obtain metadata before editing."
               : entry                                     ? "Review an edit or deletion before applying it."
                                                           : "No matching memories.");
    }

    void reviewed(JsonObject *msg) {
        auto *review = object(member(msg, "review"));
        auto *change = object(member(review, "change"));
        string hash = field(review, "digest");
        auto op = field(change, "operation");
        bool assessing = op == "set_confidence";
        if (!review || !change || !pending || json_object_get_size(review) != (assessing ? 5u : 4u) ||
            !json_object_equal(change, pending.get()) || number(review, "id") <= seen_review ||
            number(review, "generation") < 0 || !valid_digest(hash) || !proposal_current() ||
            (requested_kind.empty() ? member(msg, "kind") != nullptr : field(msg, "kind") != requested_kind))
            return;
        if (assessing) {
            auto *target = object(member(review, "target"));
            if (!valid_entry(target) || !json_object_equal(target, entry.get()))
                return;
        }
        // Do not allow a floating-point echo of a revision or an ID to match
        // an integer, even on JSON-GLib versions with numeric coercion.
        for (const char *name :
             {"id", "expected_revision", "expires_at", "confidence_permille", "half_life_ms"})
            if (!absent(pending.get(), name) && number(change, name) != number(pending.get(), name))
                return;
        digest = hash;
        // The gateway allocates strictly increasing IDs per coordinator.
        seen_review = review_id = number(review, "id");
        string body =
            op == "clear"
                ? "Clear all memories in " + selected() +
                      "\nThis deletes every entry in the scope, including expired entries and entries "
                      "outside this search. This cannot be undone."
            : assessing      ? (absent(change, "confidence_permille") ? "Remove confidence assessment"
                                                                      : "Set confidence assessment")
            : op == "delete" ? "Delete memory"
            : entry          ? "Edit memory"
                             : "Create memory";
        if (op == "put")
            body += "\nKind  " + (requested_kind.empty() ? string("note") : requested_kind);
        body += "\n\nSource pane\n" + display(object(member(msg, "context")));
        if (entry && op != "clear") {
            body += "\n\nCurrent entry\n" + display(entry.get());
            if (metadata)
                body += "\n\nCurrent metadata\n" + display(metadata.get());
        }
        body += "\n\nExact coordinator review\n" + display(review);
        show_review(Phase::review, body, "Check the scope, full change and digest. Nothing has been applied.",
                    op == "clear" ? "Delete every entry in this scope" : "Approve this change");
    }

    void receive(JsonObject *msg) {
        if (phase == Phase::idle || phase == Phase::closed || !msg)
            return;
        if (!channel->active())
            return;
        if (phase == Phase::draining) {
            if (retired.matches(*channel, msg)) {
                retired = {};
                reset("Previous request finished. Choose List to load memories.");
            }
            return;
        }
        auto type = field(msg, "type");
        if (phase == Phase::review || phase == Phase::scope_review || phase == Phase::pause_review)
            return;
        if (phase == Phase::discovering && type == "memory_scopes")
            return discovered_page(msg);
        if (type == "operation_error") {
            auto op = field(msg, "operation"), reason = field(msg, "reason");
            if ((op.starts_with("memory_") || op == "privacy") && identifier(reason))
                reset("Memory request failed · " + reason, true);
            return;
        }
        if (type == "memory_result") {
            auto result = field(msg, "status");
            if (!identifier(result))
                return;
            if (absent(msg, "review_id")) {
                if (phase == Phase::pausing && result == (paused ? "resumed" : "paused")) {
                    paused = !paused;
                    return reset(paused ? "Memory writes paused for all hosts."
                                        : "Memory writes resumed for all hosts.",
                                 true);
                }
                if (phase == Phase::granting && result == "management_scope_granted_not_model_access") {
                    auto approved = requested_scope;
                    add_scope(approved, "Managed · " + approved);
                    gtk_drop_down_set_selected(GTK_DROP_DOWN(scope), scopes.size() - 1);
                    gtk_editable_set_text(GTK_EDITABLE(query), "");
                    return reset("Management access granted for " + approved +
                                 ". Choose List to read entries.");
                }
                if (!memory_error(result))
                    return;
                if (result == "memory_paused")
                    paused = true;
                return reset("Memory request failed · " + result, true);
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
        if (phase == Phase::listing &&
            type == (channel->extended() ? "memory_list_with_metadata" : "memory_list"))
            listed(msg);
        else if (phase == Phase::proposing &&
                 type == (requested_kind.empty() ? "memory_review" : "memory_typed_review"))
            reviewed(msg);
        else if (phase == Phase::requesting_scope && type == "memory_scope_review")
            access_review(msg);
    }
};
} // namespace

void eva_memory_observe(const shared_ptr<EvaChannel> &channel, JsonObject *message) {
    auto &requests = closed_requests();
    auto old = requests.find(channel);
    if (old != requests.end() && old->second.matches(*channel, message))
        requests.erase(old);
}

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
    if (auto old = closed_requests().extract(m->channel); !old.empty()) {
        m->retired = std::move(old.mapped());
        m->phase = Phase::draining;
    }
    auto *root = pad(column(12), 16);
    auto *window = dialog(parent, "Shared Eva memory", 740, 620, root);
    g_object_set_data(G_OBJECT(window), marker, m->channel.get());
    auto *form = column(10);
    m->form = add(root, scroll(form));
    auto *scope_row = add(form, row());
    add(scope_row, label("Scope"));
    const auto &ctx = m->channel->context();
    const char *scopes[] = {"Choose a scope", nullptr};
    m->scope = add(scope_row, expand(gtk_drop_down_new_from_strings(scopes)));
    if (!ctx.project_id.empty())
        m->add_scope("project:" + ctx.project_id, "Current project · " + ctx.project_id);
    if (!ctx.task_id.empty())
        m->add_scope("task:" + ctx.task_id, "Current task · " + ctx.task_id);
    m->add_scope("global", "Global");
    if (m->scopes.size() > 2)
        gtk_drop_down_set_selected(GTK_DROP_DOWN(m->scope), 1);
    m->pause = add(scope_row, button("Pause all writes…", [m] { m->review_pause(); }));

    auto *archive = add(form, gtk_expander_new("Manage another project or task"));
    auto *tools = column(6);
    gtk_expander_set_child(GTK_EXPANDER(archive), tools);
    add(tools, label("Management only. Model access and task ownership stay unchanged."));
    auto *stored = add(tools, row());
    add(stored, button("Discover scopes", [m] { m->discover(false); }));
    m->more = add(stored, button("Next scopes", [m] { m->discover(true); }));
    m->archives = add(stored, expand(gtk_drop_down_new(nullptr, nullptr)));
    m->request = add(stored, button("Review access", [m] { m->request_access(false); }));
    auto *manual = add(tools, row());
    const char *types[] = {"Project", "Task", nullptr};
    m->archive_kind = add(manual, gtk_drop_down_new_from_strings(types));
    m->archive_id = add(manual, expand(gtk_entry_new()));
    gtk_entry_set_placeholder_text(GTK_ENTRY(m->archive_id), "Exact scope ID");
    add(manual, button("Review typed scope", [m] { m->request_access(true); }));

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
    m->metadata_box =
        add(form, gtk_expander_new(m->channel->extended() ? "Provenance and confidence" : "Entry details"));
    auto *inspection = column(6);
    gtk_expander_set_child(GTK_EXPANDER(m->metadata_box), inspection);
    m->metadata_text = label("", "monospace");
    gtk_label_set_selectable(GTK_LABEL(m->metadata_text), true);
    gtk_label_set_ellipsize(GTK_LABEL(m->metadata_text), PANGO_ELLIPSIZE_NONE);
    gtk_label_set_wrap(GTK_LABEL(m->metadata_text), true);
    gtk_label_set_wrap_mode(GTK_LABEL(m->metadata_text), PANGO_WRAP_WORD_CHAR);
    auto *facts = add(inspection, scroll(m->metadata_text));
    gtk_widget_set_size_request(facts, -1, 120);
    auto *rating = add(inspection, row());
    visible(rating, m->channel->extended());
    m->score = add(rating, expand(gtk_entry_new()));
    gtk_entry_set_placeholder_text(GTK_ENTRY(m->score), "Score 0–1000");
    m->days = add(rating, expand(gtk_entry_new()));
    gtk_entry_set_placeholder_text(GTK_ENTRY(m->days), "Half-life in days (optional)");
    m->assess = add(rating, button("Review confidence", [m] { m->confidence(); }));
    if (m->channel->extended())
        add(inspection, label("Leave both fields empty to remove the assessment.", "dim-label"));
    auto *key_row = add(form, row());
    add(key_row, label("Key"));
    m->key = add(key_row, expand(gtk_entry_new()));
    gtk_entry_set_placeholder_text(GTK_ENTRY(m->key), "e.g. editor.theme");
    const char *choices_kind[] = {"Note",       "Preference", "Project knowledge",
                                  "Experience", "Procedure",  nullptr};
    m->kind = add(key_row, gtk_drop_down_new_from_strings(choices_kind));
    visible(m->kind, m->channel->extended());
    add(form, label("Value · up to 8192 UTF-8 bytes"));
    m->value = document(true);
    gtk_widget_set_size_request(add(form, scroll(m->value)), -1, 112);
    auto *actions = add(form, row());
    m->save = add(actions, styled(button("Review creation", [m] { m->propose(false); }), "suggested-action"));
    m->remove = add(actions, button("Review deletion", [m] { m->propose(true); }));
    m->wipe = add(actions, button("Review clearing scope", [m] { m->clear_scope(); }));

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
    m->notice(m->phase == Phase::draining ? "Waiting for the previous memory request to finish…"
              : !m->chosen()              ? "Choose Global or request management access to another scope."
                                          : "List matching memories or create a new entry.");
    gtk_window_present(window);
}
} // namespace temper
