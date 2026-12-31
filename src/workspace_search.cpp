#include "workspace_search.hpp"
#include "bounded_json.hpp"
#include "workspace_text.hpp"
#include "workspace_wire.hpp"
#include <algorithm>
#include <set>
#include <stdexcept>
#include <string_view>

namespace temper::workspace::search {
namespace {
using namespace std;
constexpr auto stale = "This history match changed or is unavailable. Search again.";
void check(bool ok, const char *error = "Unexpected Workspace history response.") {
    if (!ok)
        throw runtime_error(error);
}
void active(const atomic_bool &cancelled) {
    check(!cancelled, "Workspace history request cancelled.");
}
bool visible(const string &s, size_t cap, bool multiline = false) {
    if (s.empty() || s.size() > cap || !plain(s, multiline))
        return false;
    for (auto *p = s.c_str(); *p; p = g_utf8_next_char(p))
        if (!g_unichar_isspace(g_utf8_get_char(p)))
            return true;
    return false;
}
JsonObject *object(JsonNode *n, unsigned count = 0) {
    check(n && JSON_NODE_HOLDS_OBJECT(n));
    auto *o = json_node_get_object(n);
    check(!count || json_object_get_size(o) == count);
    return o;
}
JsonObject *child(JsonObject *o, const char *key, unsigned count = 0) {
    return object(json_object_get_member(o, key), count);
}
JsonArray *array(JsonObject *o, const char *key, unsigned limit) {
    auto *n = json_object_get_member(o, key);
    check(n && JSON_NODE_HOLDS_ARRAY(n));
    auto *a = json_node_get_array(n);
    check(json_array_get_length(a) <= limit);
    return a;
}
string bounded(JsonNode *n, size_t cap) {
    check(n && json_node_get_value_type(n) == G_TYPE_STRING);
    string s = json_node_get_string(n);
    check(s.size() <= cap && g_utf8_validate(s.data(), s.size(), nullptr));
    return s;
}
string field(JsonObject *o, const char *key, size_t cap) {
    string s = bounded(json_object_get_member(o, key), cap);
    check(plain(s, false));
    return s;
}
// The host allows a literal replacement character in indexed text. Preserve
// the read-only document exactly, without changing ID or upload validation.
string indexed(JsonObject *o, const char *key, size_t cap) {
    string s = bounded(json_object_get_member(o, key), cap);
    for (auto p = s.c_str(); *p; p = g_utf8_next_char(p)) {
        auto c = g_utf8_get_char(p);
        check(c == 0xfffd || plain_character(c, true));
    }
    return s;
}
// Labels can contain line breaks and formatting characters that the host
// strips from documents. Never use these display strings as request keys.
string label_text(JsonObject *o, const char *key, size_t cap) {
    auto s = bounded(json_object_get_member(o, key), cap);
    string result;
    for (auto p = s.c_str(); *p; p = g_utf8_next_char(p)) {
        auto c = g_utf8_get_char(p);
        if (c == '\n' || c == '\t' || c == '\r')
            result += ' ';
        else if (c == 0xfffd || plain_character(c, false))
            result.append(p, g_utf8_next_char(p) - p);
        else {
            char escaped[16];
            g_snprintf(escaped, sizeof escaped, "\\u{%04X}", c);
            result += escaped;
        }
    }
    return result;
}
bool flag(JsonObject *o, const char *key) {
    auto *n = json_object_get_member(o, key);
    check(n && json_node_get_value_type(n) == G_TYPE_BOOLEAN);
    return json_node_get_boolean(n);
}
int64_t number(JsonObject *o, const char *key) {
    auto *n = json_object_get_member(o, key);
    check(n && json_node_get_value_type(n) == G_TYPE_INT64);
    // JSON-GLib saturates oversized integers. Never alias two cursors or sequences.
    auto v = json_node_get_int(n);
    check(v >= 0 && v < INT64_MAX);
    return v;
}
optional<int64_t> cursor(JsonObject *o, const char *key) {
    auto *n = json_object_get_member(o, key);
    if (n && JSON_NODE_HOLDS_NULL(n))
        return {};
    auto value = number(o, key);
    check(value > 0);
    return value;
}
bool one_of(string_view s, initializer_list<string_view> choices) {
    return ranges::find(choices, s) != choices.end();
}

// Only use IDs as opaque, source-qualified keys. A hit conveys no controller,
// provider access, path access or authority from the optional row facts.
bool valid(const Hit &h) {
    string_view prefix = h.kind == "Api"   ? "jterm:api:"
                         : h.kind == "Cli" ? "jterm:cli:v1:"
                                           : "jterm:task:v1:";
    return one_of(h.kind, {"Api", "Cli", "Task"}) && h.conversation.starts_with(prefix) &&
           h.conversation.size() > prefix.size() && visible(h.conversation, 32768) &&
           visible(h.event_id, 512) && visible(h.revision, 256) &&
           one_of(h.source, {"Metadata", "ApiMessage", "NativeTurn", "ProviderHistory", "ImportedHistory",
                             "Validation"}) &&
           (h.source == "ApiMessage") == h.message_sequence.has_value() &&
           (!h.message_sequence ||
            (h.kind == "Api" && *h.message_sequence > 0 && *h.message_sequence < INT64_MAX));
}

Hit decode(JsonObject *item) {
    auto *row = child(item, "row");
    auto *anchor = child(item, "anchor", 3);
    Hit h;
    h.conversation = field(row, "id", 32768);
    h.kind = field(row, "kind", 8);
    h.title = label_text(row, "title", 512);
    h.provider = label_text(row, "provider", 64);
    h.cwd = label_text(row, "cwd", 8192);
    h.archived = flag(row, "archived");
    flag(row, "pinned");
    number(row, "updated_at_ms");
    bounded(json_object_get_member(row, "preview"), 4096);
    check(one_of(field(row, "runtime", 16),
                 {"Idle", "Starting", "Running", "Attached", "Stopping", "Exited", "Failed", "Conflict"}));
    auto *tags = array(row, "tags", 16);
    for (unsigned i = 0; i < json_array_get_length(tags); ++i)
        bounded(json_array_get_element(tags, i), 64);
    if (json_object_has_member(row, "facts"))
        child(row, "facts");
    h.event_id = field(anchor, "event_id", 512);
    h.revision = field(anchor, "revision", 256);
    h.message_sequence = cursor(anchor, "message_sequence");
    h.source = field(item, "source", 32);
    h.truncated = flag(item, "truncated");
    h.snippet = indexed(item, "snippet", 302 * 4);
    check(valid(h) && g_utf8_strlen(h.snippet.c_str(), -1) <= 302);
    return h;
}

struct Command {
    unique_ptr<JsonNode, decltype(&json_node_unref)> root{json_node_new(JSON_NODE_OBJECT), json_node_unref};
    JsonObject *args = json_object_new();
    explicit Command(const char *name) {
        auto *o = json_object_new();
        json_node_take_object(root.get(), o);
        json_object_set_object_member(o, name, args);
    }
    auto send(const atomic_bool &cancelled) const {
        active(cancelled);
        g_autofree char *json = json_to_string(root.get(), false);
        auto wire = request(json, cancelled);
        active(cancelled);
        return parse_bounded_object(wire);
    }
};

JsonObject *reply(JsonParser *parser, const char *tag, const char *error) {
    auto *root = object(json_parser_get_root(parser), 1);
    check(!json_object_has_member(root, "Error"), "This Workspace host cannot provide history.");
    auto *result = child(root, "Reply", 1);
    // Host errors may quote user queries, paths or internal details.
    check(!json_object_has_member(result, "Err"), error);
    return child(child(result, "Ok", 1), tag, 1);
}
} // namespace

unsigned Filters::count() const {
    return !provider.empty() + !project.empty() + (kind != Kind::All) + attention + running + pinned;
}

string Filters::qualify(string query) const {
    // Use the host's query grammar. Relative project names are meaningful,
    // so do not canonicalize them or resolve anything on the local machine.
    auto append = [&](const char *field, const string &value) {
        if (value.empty())
            return;
        query += field;
        query += '"';
        for (char ch : value) {
            if (ch == '\\' || ch == '"')
                query += '\\';
            query += ch;
        }
        query += '"';
    };
    append(" provider:", provider);
    append(" project:", project);
    if (attention)
        query += " is:attention";
    if (running)
        query += " is:running";
    if (pinned)
        query += " is:pinned";
    if (kind == Kind::Api)
        query += " kind:api";
    if (kind == Kind::Cli)
        query += " kind:cli";
    if (kind == Kind::Task)
        query += " kind:task";
    return query;
}

bool Hit::same_anchor(const Hit &other) const {
    return conversation == other.conversation && event_id == other.event_id && revision == other.revision &&
           message_sequence == other.message_sequence;
}

Page fetch(const Query &q, const atomic_bool &cancelled) {
    check(visible(q.query, 4096, true), "Enter a visible search query of up to 4096 bytes.");
    check((q.conversation.empty() || visible(q.conversation, 32768)) && q.limit >= 1 && q.limit <= 100 &&
              (!q.before || (*q.before > 0 && *q.before < INT64_MAX)),
          "Invalid Workspace history request.");
    Command command("Search");
    auto *args = json_object_new();
    json_object_set_object_member(command.args, "request", args);
    json_object_set_string_member(args, "query", q.query.c_str());
    if (q.conversation.empty())
        json_object_set_null_member(args, "conversation");
    else
        json_object_set_string_member(args, "conversation", q.conversation.c_str());
    if (q.before)
        json_object_set_int_member(args, "before", *q.before);
    else
        json_object_set_null_member(args, "before");
    json_object_set_int_member(args, "limit", q.limit);
    json_object_set_boolean_member(args, "include_archived", q.include_archived);

    auto parser = command.send(cancelled);
    auto *body =
        reply(parser.get(), "Search", "Workspace declined this search. Check the query and filters.");
    auto *page = child(body, "page", 3);
    Page result;
    // The host may stop after scanning 4096 candidates, even with no hits.
    result.next_before = cursor(page, "next_before");
    check(!result.next_before || !q.before || *result.next_before < *q.before);
    auto *c = child(page, "coverage", 6);
    result.coverage = {number(c, "conversations"),         number(c, "indexed_documents"),
                       number(c, "pending_conversations"), number(c, "pending_messages"),
                       number(c, "external_documents"),    flag(c, "provider_history_complete")};
    auto *hits = array(page, "hits", q.limit);
    set<pair<string, string>> events;
    for (unsigned i = 0; i < json_array_get_length(hits); ++i) {
        active(cancelled);
        auto h = decode(object(json_array_get_element(hits, i), 5));
        check((q.conversation.empty() || q.conversation == h.conversation) &&
              events.emplace(h.conversation, h.event_id).second);
        result.hits.push_back(std::move(h));
    }
    active(cancelled);
    return result;
}

Document read(const Hit &h, const atomic_bool &cancelled) {
    check(valid(h), stale);
    Command command("ReadSearchDocument");
    json_object_set_string_member(command.args, "conversation", h.conversation.c_str());
    json_object_set_string_member(command.args, "event_id", h.event_id.c_str());
    json_object_set_string_member(command.args, "revision", h.revision.c_str());
    auto parser = command.send(cancelled);
    auto *document = child(reply(parser.get(), "SearchDocument", stale), "document", 7);
    check(field(document, "conversation", 32768) == h.conversation &&
              field(document, "event_id", 512) == h.event_id &&
              field(document, "revision", 256) == h.revision &&
              cursor(document, "message_sequence") == h.message_sequence &&
              field(document, "source", 32) == h.source && flag(document, "truncated") == h.truncated,
          stale);
    auto body = indexed(document, "text", 256 * 1024);
    active(cancelled);
    return {std::move(body), h.truncated};
}
} // namespace temper::workspace::search
