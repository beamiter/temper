#include "codex.hpp"
#include "codex_json.hpp"
#include <algorithm>
#include <set>
#include <stdexcept>

namespace temper::codex {
namespace {
using namespace std;
constexpr size_t max_text = 64 * 1024, max_total = 2 * 1024 * 1024;

void require(bool valid) {
    if (!valid)
        throw runtime_error("Invalid or oversized Codex response.");
}

JsonNode *field(JsonObject *o, const char *key) {
    auto *n = o ? json_object_get_member(o, key) : nullptr;
    return n && !JSON_NODE_HOLDS_NULL(n) ? n : nullptr;
}
JsonObject *object(JsonNode *n) {
    return n && JSON_NODE_HOLDS_OBJECT(n) ? json_node_get_object(n) : nullptr;
}
JsonArray *array(JsonObject *o, const char *key) {
    auto *n = field(o, key);
    return n && JSON_NODE_HOLDS_ARRAY(n) ? json_node_get_array(n) : nullptr;
}
JsonObject *at(JsonArray *a, unsigned i) {
    return object(json_array_get_element(a, i));
}
string_view text(JsonObject *o, const char *key) {
    auto *n = field(o, key);
    return n && json_node_get_value_type(n) == G_TYPE_STRING ? string_view(json_node_get_string(n))
                                                             : string_view{};
}
bool identifier(string_view id, bool thread = false) {
    return !id.empty() && id.size() <= 128 && ranges::all_of(id, [thread](unsigned char c) {
        return g_ascii_isalnum(c) || c == '-' || c == '_' || (!thread && (c == '.' || c == ':'));
    });
}
bool unsafe(gunichar c) {
    return g_unichar_iscntrl(c) || g_unichar_type(c) == G_UNICODE_FORMAT || c == 0x2028 || c == 0x2029;
}
bool plain(string_view s) {
    if (!g_utf8_validate(s.data(), s.size(), nullptr))
        return false;
    for (size_t i = 0; i < s.size(); i = g_utf8_next_char(s.data() + i) - s.data())
        if (unsafe(g_utf8_get_char(s.data() + i)))
            return false;
    return true;
}

bool components(string_view path) {
    while (!path.empty()) {
        auto end = path.find('/');
        auto part = path.substr(0, end);
        if (part.empty() || part == "." || part == "..")
            return false;
        if (end == path.npos)
            return true;
        path.remove_prefix(end + 1);
    }
    return false;
}
bool project_path(string_view path) {
    return path.starts_with('/') && path.size() <= 4096 && plain(path) &&
           (path == "/" || components(path.substr(1)));
}

// No path resolution or file reads. The index and preview must independently
// revalidate any reference before use. Only show project-relative summaries.
string_view relative(string_view path, string_view project) {
    // A change names a file, never a line range. Do not let the reference
    // index reinterpret a literal colon in a filename as a location suffix.
    if (path.empty() || path.size() > 2048 || path.find(':') != path.npos || !plain(path))
        return {};
    if (path.starts_with('/')) {
        if (!path.starts_with(project) || (project != "/" && !path.substr(project.size()).starts_with('/')))
            return {};
        path.remove_prefix(project.size() + (project != "/"));
    }
    if (path.starts_with("./"))
        path.remove_prefix(2);
    if (project.size() + 1 + path.size() > 4096 || !components(path) || path.find('\\') != path.npos ||
        path.find("�") != path.npos)
        return {};
    return path;
}

// Keep tabs and line breaks in the transcript. Replacement, rather than
// stripping, prevents joining two pieces of an unsafe path into a valid one.
bool append(string &out, string_view value, bool title = false) {
    size_t limit = title ? 180 : max_text;
    for (size_t i = 0; i < value.size();) {
        auto *p = value.data() + i;
        auto ch = g_utf8_get_char(p);
        string_view part(p, g_utf8_next_char(p) - p);
        i += part.size();
        if (title && (unsafe(ch) || g_unichar_isspace(ch))) {
            if (out.empty() || out.back() == ' ')
                continue;
            part = " ";
        } else if (ch == '\r') {
            if (i < value.size() && value[i] == '\n')
                continue;
            part = "\n";
        } else if (ch != '\t' && ch != '\n' && ch != 0x200c && ch != 0x200d && unsafe(ch))
            part = "�";
        if (out.size() + part.size() > limit) {
            while (out.size() > limit - 3)
                out.resize(g_utf8_find_prev_char(out.data(), out.data() + out.size()) - out.data());
            out += "…";
            return false;
        }
        out += part;
    }
    return true;
}

Thread header(JsonObject *o, string_view project) {
    auto id = text(o, "id");
    if (text(o, "cwd") != project || !identifier(id, true))
        return {};
    if (auto *n = field(o, "ephemeral");
        n && (json_node_get_value_type(n) != G_TYPE_BOOLEAN || json_node_get_boolean(n)))
        return {};
    if (auto *n = field(o, "source")) {
        auto source = text(o, "source");
        auto *custom = object(n);
        if (custom ? (json_object_has_member(custom, "subAgent") || text(custom, "custom").empty())
                   : (source != "cli" && source != "vscode" && source != "appServer" && source != "exec" &&
                      source != "unknown"))
            return {};
    }
    Thread result;
    result.id = id;
    for (auto key : {"name", "preview"}) {
        append(result.title, text(o, key), true);
        if (!result.title.empty()) {
            if (result.title.back() == ' ')
                result.title.pop_back();
            break;
        }
    }
    if (result.title.empty())
        result.title = "Untitled conversation";
    if (auto *stamp = field(o, "updatedAt"); stamp && json_node_get_value_type(stamp) == G_TYPE_INT64) {
        auto seconds = json_node_get_int(stamp);
        if (seconds > 0 && seconds <= 253402300799) // GDateTime through year 9999.
            result.updated = seconds;
    }
    return result;
}

bool visible_answer(JsonObject *o) {
    auto phase = text(o, "phase");
    if (field(o, "phase") && phase != "commentary" && phase != "partial_answer" && phase != "final_answer")
        return false;
    if (field(o, "display"))
        return false;
    auto *n = field(o, "moderation");
    if (!n)
        return true;
    auto *moderation = object(n);
    auto *flag = field(moderation, "moderated");
    if (!flag || json_node_get_value_type(flag) != G_TYPE_BOOLEAN)
        return false;
    auto *display = field(moderation, "display");
    if (!display)
        return !json_node_get_boolean(flag);
    auto *d = object(display);
    auto *v = field(d, "version");
    auto policy = text(d, "trustedContacts");
    return v && json_node_get_value_type(v) == G_TYPE_INT64 && json_node_get_int(v) == 1 &&
           text(d, "mode") == "show" && (policy == "check" || policy == "skip");
}

bool has_body(string_view diff) {
    for (auto *p = diff.data(), *end = p + diff.size(); p < end; p = g_utf8_next_char(p))
        if (!g_unichar_isspace(g_utf8_get_char(p)))
            return true;
    return false;
}

void changes(JsonObject *item, string_view project, Message &m, bool &truncated) {
    auto *list = array(item, "changes");
    auto status = text(item, "status");
    if (!list || !json_array_get_length(list) ||
        (status != "completed" && status != "failed" && status != "declined" && status != "inProgress")) {
        truncated = true;
        return;
    }
    m.status = status;
    bool complete = status == "completed";
    set<string_view> seen;
    for (unsigned i = 0; i < json_array_get_length(list); ++i) {
        auto *file = at(list, i);
        auto *kind = object(field(file, "kind"));
        auto type = text(kind, "type");
        auto from = text(file, "path"), to = text(kind, "move_path");
        auto old_name = relative(from, project), new_name = relative(to, project);
        auto diff = text(file, "diff");
        if (old_name.empty() || !diff.data() || (type != "add" && type != "update" && type != "delete") ||
            (field(kind, "move_path") && (type != "update" || new_name.empty()))) {
            truncated = true;
            complete = false;
            continue;
        }
        if (m.paths.size() + 1 + !to.empty() > 128) {
            truncated = true;
            return;
        }
        // The rendered view normalizes carriage returns. Never infer that
        // two raw patches are equal from a normalized representation.
        complete = complete && has_body(diff) && diff.find('\r') == string_view::npos &&
                   !seen.contains(old_name) &&
                   (new_name.empty() || (!seen.contains(new_name) && old_name != new_name));
        string summary = !to.empty()        ? "Move "
                         : type == "add"    ? "Add "
                         : type == "delete" ? "Delete "
                                            : "Update ";
        summary += old_name;
        if (!to.empty())
            summary += " → " + string(new_name);
        if ((!m.text.empty() && !append(m.text, "\n\n")) || !append(m.text, summary)) {
            truncated = true;
            return;
        }
        if (seen.insert(old_name).second)
            m.paths.emplace_back(from);
        if (!new_name.empty() && seen.insert(new_name).second)
            m.paths.emplace_back(to);
        if (!diff.empty() && (!append(m.text, "\n") || !append(m.text, diff))) {
            truncated = true;
            return;
        }
    }
    // A clipped or sanitized patch can look identical after a hidden change.
    // Keep it readable, but never use it to carry a review across refresh.
    m.complete = complete && m.text.find("…") == string::npos && m.text.find("�") == string::npos;
}

Message message(JsonObject *o, string_view project, bool &truncated) {
    Message m;
    auto type = text(o, "type");
    if (type == "userMessage") {
        m.role = "user";
        auto *items = array(o, "content");
        if (!items)
            truncated = true;
        for (unsigned i = 0; items && i < json_array_get_length(items); ++i) {
            auto *part = at(items, i);
            if (text(part, "type") != "text")
                continue;
            auto value = text(part, "text");
            if (!value.data())
                truncated = true;
            if (!value.empty() && ((!m.text.empty() && !append(m.text, "\n")) || !append(m.text, value))) {
                truncated = true;
                break;
            }
        }
    } else if (type == "agentMessage" && visible_answer(o)) {
        m.role = "assistant";
        auto value = text(o, "text");
        if (!value.data() || !append(m.text, value))
            truncated = true;
    } else if (type == "fileChange") {
        m.role = "change";
        changes(o, project, m, truncated);
    } else if (type.empty())
        truncated = true;
    return m;
}
} // namespace

Page parse_list(std::string_view json, const std::string &project) {
    require(project_path(project));
    auto parser = parse_codex_object(json);
    auto *root = json_node_get_object(json_parser_get_root(parser.get()));
    auto *data = array(root, "data");
    require(data && json_array_get_length(data) <= 4096);
    Page result;
    if (auto *cursor = field(root, "nextCursor")) {
        auto next = text(root, "nextCursor");
        require(json_node_get_value_type(cursor) == G_TYPE_STRING && next.size() <= 4096 && plain(next));
        result.next = next;
    }
    set<string> seen;
    for (unsigned i = 0; i < json_array_get_length(data); ++i) {
        auto t = header(at(data, i), project);
        if (!t.id.empty() && seen.insert(t.id).second)
            result.threads.push_back(std::move(t));
    }
    return result;
}

Conversation parse_read(std::string_view json, const std::string &project, const std::string &id) {
    require(project_path(project) && identifier(id, true));
    auto parser = parse_codex_object(json);
    auto *root = json_node_get_object(json_parser_get_root(parser.get()));
    auto *thread = object(field(root, "thread"));
    Conversation result;
    result.thread = header(thread, project);
    if (result.thread.id != id)
        throw runtime_error("The Codex conversation no longer matches this project.");
    auto *turns = array(thread, "turns");
    require(turns);
    // Retain the newest suffix without allocating the entire transcript twice.
    size_t remaining = max_total;
    set<string_view> turn_ids;
    // Keep showing the newest duplicate, but its identity is ambiguous for
    // review. An empty item ID disqualifies the entire duplicate turn.
    set<pair<string_view, string_view>> ambiguous;
    for (unsigned t = json_array_get_length(turns); t-- > 0;) {
        auto *turn = at(turns, t);
        auto turn_id = text(turn, "id");
        auto *items = array(turn, "items");
        auto view = text(turn, "itemsView");
        if (!identifier(turn_id) || !turn_ids.insert(turn_id).second || !items) {
            if (identifier(turn_id))
                ambiguous.emplace(turn_id, "");
            result.truncated = true;
            continue;
        }
        if (field(turn, "itemsView") && view != "full") {
            result.truncated = true;
            if (view != "summary")
                continue;
        }
        set<string_view> ids;
        for (unsigned i = json_array_get_length(items); i-- > 0;) {
            auto *item = at(items, i);
            auto item_id = text(item, "id");
            if (identifier(item_id) && !ids.insert(item_id).second) {
                ambiguous.emplace(turn_id, item_id);
                result.truncated = true;
                continue;
            }
            auto m = message(item, project, result.truncated);
            if (view != "full" && json_object_has_member(turn, "itemsView"))
                m.complete = false;
            if (m.text.empty())
                continue;
            if (!identifier(item_id)) {
                result.truncated = true;
                continue;
            }
            size_t bytes = m.text.size();
            for (auto &path : m.paths)
                bytes += path.size();
            if (result.messages.size() == 1000 || bytes > remaining) {
                result.truncated = true;
                goto done;
            }
            remaining -= bytes;
            m.turn = turn_id;
            m.id = item_id;
            result.messages.push_back(std::move(m));
        }
    }
done:
    for (auto &m : result.messages)
        if (m.complete && (ambiguous.contains({m.turn, ""}) || ambiguous.contains({m.turn, m.id})))
            m.complete = false;
    ranges::reverse(result.messages);
    return result;
}
} // namespace temper::codex
