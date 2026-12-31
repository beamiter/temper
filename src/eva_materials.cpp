#include "eva_materials.hpp"
#include "ui.hpp"
#include "workspace_context.hpp"
#include "workspace_text.hpp"
#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <set>
#include <stdexcept>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace temper::materials {
using namespace std;
namespace {
constexpr size_t max_upload = 524288;
string sha(const string &s) {
    return ui::take(g_compute_checksum_for_string(G_CHECKSUM_SHA256, s.data(), s.size()));
}
bool valid_id(const string &s) {
    return !s.empty() && s.size() <= 128 && ranges::all_of(s, [](unsigned char c) {
        return g_ascii_isalnum(c) || c == '-' || c == '_' || c == '.' || c == ':';
    });
}
void check_text(const string &s) {
    if (!g_utf8_validate(s.data(), s.size(), nullptr))
        throw runtime_error("Choose plain UTF-8 text without NUL bytes.");
    for (auto *p = s.c_str(); *p; p = g_utf8_next_char(p)) {
        auto c = g_utf8_get_char(p);
        if ((g_unichar_iscntrl(c) && c != '\n' && c != '\r' && c != '\t') || (c >= 0x202a && c <= 0x202e) ||
            (c >= 0x2066 && c <= 0x2069))
            throw runtime_error("Remove control characters and bidirectional overrides before review.");
    }
}
string field(JsonObject *o, const char *key) {
    auto *v = json_object_get_member(o, key);
    return v && json_node_get_value_type(v) == G_TYPE_STRING ? json_node_get_string(v) : "";
}
int64_t number(JsonObject *o, const char *key) {
    auto *v = json_object_get_member(o, key);
    return v && json_node_get_value_type(v) == G_TYPE_INT64 ? json_node_get_int(v) : -1;
}
void set(JsonObject *o, const char *key, const string &s) {
    json_object_set_string_member(o, key, s.c_str());
}
struct Descriptor {
    int fd;
    explicit Descriptor(int f) : fd(f) {}
    ~Descriptor() {
        if (fd >= 0)
            close(fd);
    }
    Descriptor(const Descriptor &) = delete;
    Descriptor &operator=(const Descriptor &) = delete;
};
string read_local(const string &path, bool stored) {
    if (path.empty() || path[0] != '/' || path.find('\0') != string::npos)
        throw runtime_error("Choose a local file.");
    Descriptor file(open(path.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC));
    struct stat st{};
    if (file.fd < 0 || fstat(file.fd, &st) || !S_ISREG(st.st_mode))
        throw runtime_error(stored ? "No readable saved materials in this project and task."
                                   : "Choose a regular file, not a folder or symbolic link.");
    if (stored && (st.st_uid != getuid() || (st.st_mode & 0077)))
        throw runtime_error("Saved materials must be private to the current user.");
    size_t cap = stored ? max_upload : 1024 * 1024;
    auto error = stored ? "Invalid saved materials." : "Choose a file up to 1 MiB or paste an excerpt.";
    if (st.st_size < 0 || size_t(st.st_size) > cap)
        throw runtime_error(error);
    string contents(st.st_size + 1, '\0');
    size_t len = 0;
    while (len < contents.size()) {
        auto n = read(file.fd, contents.data() + len, contents.size() - len);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
            throw runtime_error("Could not read the file.");
        if (!n)
            break;
        len += size_t(n);
    }
    if (len != size_t(st.st_size))
        throw runtime_error("File size changed while reading. Try again.");
    contents.resize(len);
    check_text(contents);
    return contents;
}
struct Folder {
    string path = string(g_get_user_data_dir()) + "/temper/materials";
    Descriptor lock{-1};
    Folder() {
        if (g_mkdir_with_parents(path.c_str(), 0700))
            throw runtime_error("Cannot create the local materials directory.");
        lock.fd = open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        struct stat st{};
        if (lock.fd < 0 || fstat(lock.fd, &st) || st.st_uid != getuid() || (st.st_mode & 0077))
            throw runtime_error("The materials directory must be private to the current user.");
        if (flock(lock.fd, LOCK_EX | LOCK_NB))
            throw runtime_error("Another window is saving materials. Try again.");
    }
    bool exists(const string &file, const string &baseline) const {
        struct stat st{};
        if (lstat(file.c_str(), &st) == 0) {
            if (baseline.empty())
                throw runtime_error("A saved set already exists. Load it before replacing it.");
            if (sha(read_local(file, true)) == baseline)
                return true;
        } else if (errno == ENOENT && baseline.empty())
            return false;
        throw runtime_error("The saved set changed in another window. Reload it before continuing.");
    }
};
} // namespace

string read_excerpt(const string &path) {
    return read_local(path, false);
}
string Item::display_kind() const {
    auto name = kind == "FileExcerpt"           ? "File excerpt"
                : kind == "ConversationExcerpt" ? "Conversation excerpt"
                                                : kind;
    return truncated ? name + " · Partial" : name;
}
size_t Packet::bytes() const {
    size_t result = 0;
    for (const auto &s : notes)
        result += s.size();
    for (const auto &item : items)
        result += item.text.size() + item.label.size();
    return result;
}
string Packet::encode() const {
    if (!valid_id(project) || !valid_id(conversation) || revision <= 0)
        throw runtime_error("Choose a project before reviewing materials.");
    if (items.size() > max_items || bytes() > max_bytes)
        throw runtime_error(
            "Use up to 16 materials and 65,536 UTF-8 bytes including labels and project notes.");
    if (!bytes())
        throw runtime_error("Add a project note or a material first.");
    g_autoptr(JsonNode) node = json_node_new(JSON_NODE_OBJECT);
    auto *obj = json_object_new();
    json_node_take_object(node, obj);
    json_object_set_int_member(obj, "schema_version", 1);
    set(obj, "project_id", project);
    set(obj, "conversation", conversation);
    json_object_set_int_member(obj, "revision", revision);
    for (size_t i = 0; i < notes.size(); ++i) {
        check_text(notes[i]);
        set(obj, fields[i], notes[i]);
    }
    auto *array = json_array_new();
    json_object_set_array_member(obj, "materials", array);
    for (const auto &item : items) {
        if (ranges::find(kinds, item.kind) == kinds.end() || item.label.empty() || item.label.size() > 256 ||
            item.label.find_first_of("\n\r\t") != string::npos || item.text.empty())
            throw runtime_error(
                "Each material needs a type, a one-line label up to 256 bytes and some text.");
        check_text(item.label);
        check_text(item.text);
        auto *o = json_object_new();
        set(o, "id", "item-" + to_string(1 + json_array_get_length(array)));
        set(o, "label", item.label);
        set(o, "kind", item.kind);
        set(o, "text", item.text);
        json_object_set_null_member(o, "source");
        json_object_set_boolean_member(o, "truncated", item.truncated);
        json_array_add_object_element(array, o);
    }
    auto wire = ui::take(json_to_string(node, false));
    if (wire.size() > max_upload)
        throw runtime_error("Encoded materials exceed 512 KiB.");
    return wire;
}
Packet Packet::decode(const string &data, const string &project) {
    auto invalid = [] { return runtime_error("This saved set is invalid or belongs to another project."); };
    if (data.size() > max_upload || !g_utf8_validate(data.data(), data.size(), nullptr))
        throw invalid();
    g_autoptr(JsonNode) node = json_from_string(data.c_str(), nullptr);
    if (!node || !JSON_NODE_HOLDS_OBJECT(node))
        throw invalid();
    auto *o = json_node_get_object(node);
    Packet result;
    result.project = field(o, "project_id");
    result.conversation = field(o, "conversation");
    result.revision = number(o, "revision");
    auto *a = json_object_get_member(o, "materials");
    if (result.project != project || !a || !JSON_NODE_HOLDS_ARRAY(a))
        throw invalid();
    for (size_t i = 0; i < fields.size(); ++i)
        result.notes[i] = field(o, fields[i]);
    auto *items = json_node_get_array(a);
    if (json_array_get_length(items) > max_items)
        throw invalid();
    for (guint i = 0; i < json_array_get_length(items); ++i) {
        auto *node = json_array_get_element(items, i);
        if (!JSON_NODE_HOLDS_OBJECT(node))
            throw invalid();
        auto *m = json_node_get_object(node);
        auto *partial = json_object_get_member(m, "truncated");
        if (!partial || json_node_get_value_type(partial) != G_TYPE_BOOLEAN)
            throw invalid();
        result.items.push_back(
            {field(m, "kind"), field(m, "label"), field(m, "text"), bool(json_node_get_boolean(partial))});
    }
    // Only accept the exact format written by this editor, including no
    // hidden metadata, fabricated sources or silently truncated materials.
    if (result.encode() != data)
        throw invalid();
    return result;
}
string Packet::preview() const {
    string result =
        "Project   " + project + "\nSet   " + conversation + "   ·   Revision " + to_string(revision);
    constexpr array titles{"Goal", "Completed", "Remaining", "Constraints"};
    for (size_t i = 0; i < notes.size(); ++i)
        if (!notes[i].empty())
            result += "\n\n" + string(titles[i]) + "\n" + notes[i];
    for (size_t i = 0; i < items.size(); ++i) {
        const auto &m = items[i];
        result += "\n\n" + to_string(i + 1) + ".  " + m.label + "   ·   " + m.display_kind() + "   ·   " +
                  to_string(m.text.size()) + " bytes\n" + m.text;
    }
    return result;
}

namespace {
// Preserve the Workspace owner's identifiers and evidence. Unlike the local
// editor, this path must never generate IDs, infer sources or trim content.
struct WorkspacePacket {
    string wire;
    size_t bytes;
};

void workspace_text(const string &s, size_t cap, bool body = false) {
    if (s.size() > cap || (!body && s.empty()) || !workspace::plain(s, body))
        throw runtime_error("Invalid or oversized saved Workspace text.");
}

WorkspacePacket workspace_packet(const workspace::Context &context) {
    const auto &t = context.task;
    if (!valid_id(t.project) || t.project_revision <= 0 || t.project_revision == INT64_MAX ||
        t.source_sequence < 0 || t.source_sequence == INT64_MAX || context.revision <= 0 ||
        context.revision == INT64_MAX || t.task_id.size() != 36 ||
        !g_uuid_string_is_valid(t.task_id.c_str()) || t.task_id.find_first_of("ABCDEF") != string::npos ||
        !context.cwd.starts_with('/'))
        throw runtime_error("Invalid saved Workspace task or revision.");
    workspace_text(t.conversation, 32768);
    workspace_text(t.run_id, 256);
    const char *run = t.run_id.c_str();
    while (*run && g_unichar_isspace(g_utf8_get_char(run)))
        run = g_utf8_next_char(run);
    if (!*run)
        throw runtime_error("Missing Workspace run identity.");
    workspace_text(context.cwd, 4096);
    if (!t.repository.empty())
        workspace_text(t.repository, 4096);
    if (context.materials.size() > max_items)
        throw runtime_error("The saved Workspace packet exceeds 16 materials.");
    size_t bytes = 0;
    auto account = [&](const string &s, size_t cap = max_bytes) {
        workspace_text(s, min(cap, max_bytes - bytes), true);
        bytes += s.size();
    };
    g_autoptr(JsonNode) node = json_node_new(JSON_NODE_OBJECT);
    auto *obj = json_object_new();
    json_node_take_object(node, obj);
    json_object_set_int_member(obj, "schema_version", 1);
    set(obj, "project_id", t.project);
    set(obj, "conversation", t.conversation);
    json_object_set_int_member(obj, "revision", context.revision);
    for (size_t i = 0; i < fields.size(); ++i) {
        account(context.notes[i]);
        set(obj, fields[i], context.notes[i]);
    }
    auto *array = json_array_new();
    json_object_set_array_member(obj, "materials", array);
    std::set<string_view> ids;
    for (const auto &m : context.materials) {
        if (!valid_id(m.id) || !ids.insert(m.id).second || ranges::find(kinds, m.kind) == kinds.end())
            throw runtime_error("Invalid or repeated Workspace material identity or type.");
        account(m.label, 256);
        account(m.text);
        auto *item = json_object_new();
        json_array_add_object_element(array, item);
        set(item, "id", m.id);
        set(item, "label", m.label);
        set(item, "kind", m.kind);
        set(item, "text", m.text);
        if (m.conversation.empty() && m.event_id.empty() && m.revision.empty()) {
            json_object_set_null_member(item, "source");
        } else {
            workspace_text(m.conversation, 32768);
            workspace_text(m.event_id, 512);
            workspace_text(m.revision, 256);
            auto *source = json_object_new();
            json_object_set_object_member(item, "source", source);
            set(source, "conversation", m.conversation);
            set(source, "event_id", m.event_id);
            set(source, "revision", m.revision);
        }
        json_object_set_boolean_member(item, "truncated", m.truncated);
    }
    auto wire = ui::take(json_to_string(node, false));
    if (wire.size() > max_upload)
        throw runtime_error("Encoded Workspace materials exceed 512 KiB.");
    return {std::move(wire), bytes};
}
} // namespace

string workspace_preview(const workspace::Context &context) {
    const auto packet = workspace_packet(context);
    const auto &t = context.task;
    string result = "Workspace task   " + t.task_id + "\nRun   " + t.run_id + "\nDirectory   " + context.cwd +
                    "\nProject revision   " + to_string(t.project_revision) + "\nSource sequence   " +
                    to_string(t.source_sequence);
    if (!t.repository.empty())
        result += "\nRepository   " + t.repository;
    result += "\n\nSaved materials   ·   " + to_string(packet.bytes) + " text bytes\nProject   " + t.project +
              "\nConversation   " + t.conversation + "\nSaved revision   " + to_string(context.revision);
    constexpr array titles{"Goal", "Completed", "Remaining", "Constraints"};
    for (size_t i = 0; i < titles.size(); ++i)
        result += "\n\n" + string(titles[i]) + "\n" + context.notes[i];
    for (size_t i = 0; i < context.materials.size(); ++i) {
        const auto &m = context.materials[i];
        result += "\n\nMaterial " + to_string(i + 1) + "   ·   " + m.kind + "\nID   " + m.id + "\nLabel   " +
                  m.label;
        if (m.conversation.empty())
            result += "\nAuthored material";
        else
            result += "\nSource conversation   " + m.conversation + "\nSource event   " + m.event_id +
                      "\nSource revision   " + m.revision;
        result += m.truncated ? "\nCoverage   Partial (truncated)" : "\nCoverage   Complete saved material";
        result += "\nText   ·   " + to_string(m.text.size()) + " bytes\n" + m.text;
    }
    return result;
}

Store::Store(const EvaContext &context)
    : project(context.project_id), name(sha(project + "\n" + context.task_id) + ".json") {
}
Packet Store::load() {
    Folder folder;
    auto data = read_local(folder.path + "/" + name, true);
    auto packet = Packet::decode(data, project);
    baseline = sha(data);
    return packet;
}
void Store::save(const Packet &packet) {
    if (packet.project != project)
        throw runtime_error("The active project changed.");
    auto data = packet.encode();
    Folder folder;
    auto file = folder.path + "/" + name;
    folder.exists(file, baseline);
    if (!g_file_set_contents_full(file.c_str(), data.data(), data.size(), G_FILE_SET_CONTENTS_CONSISTENT,
                                  0600, nullptr))
        throw runtime_error("Could not save project materials.");
    baseline = sha(data);
}
void Store::verify() const {
    if (!baseline.empty()) {
        Folder folder;
        folder.exists(folder.path + "/" + name, baseline);
    }
}
void Store::remove() {
    Folder folder;
    auto file = folder.path + "/" + name;
    if (!folder.exists(file, baseline) || unlink(file.c_str()))
        throw runtime_error("No saved set could be removed.");
    baseline.clear();
}

Upload::Upload(shared_ptr<EvaChannel> channel) : channel(std::move(channel)) {
}
JsonObject *Upload::request(const char *type) const {
    auto *o = json_object_new();
    set(o, "type", type);
    json_object_set_object_member(o, "context", channel->context().encode());
    set(o, "packet_id", packet_id);
    return o;
}
void Upload::clear() {
    state = State::Empty;
    packet_id.clear();
    conversation.clear();
    payload.clear();
    digest.clear();
    receipt.clear();
    sequence = offset = count = bytes = 0;
    revision = deadline = 0;
    notice.clear();
}
void Upload::cancel() {
    auto *o = busy() ? request("workspace_context_cancel") : nullptr;
    clear();
    if (o)
        channel->send(o);
}
void Upload::fail(const string &message) {
    cancel();
    notice = message;
}
bool Upload::expire(int64_t now) {
    if (!busy() || (channel->active() && now < deadline))
        return false;
    fail("Review expired or disconnected. Review these materials again.");
    return true;
}
bool Upload::transmit(JsonObject *o) {
    if (channel->send(o))
        return true;
    clear();
    notice = "Local coordinator unavailable. Review again.";
    return false;
}
bool Upload::begin(const Packet &packet) {
    if (busy())
        return false;
    if (!channel->extended() || !channel->active() || channel->context().project_id.empty() ||
        channel->context().project_id != packet.project) {
        notice = "Select the same project on a compatible Eva coordinator.";
        return false;
    }
    try {
        payload = packet.encode();
    } catch (const exception &e) {
        notice = e.what();
        return false;
    }
    return start(packet.conversation, packet.revision, packet.items.size(), packet.bytes());
}
bool Upload::begin_workspace(const workspace::Context &context) {
    if (busy())
        return false;
    const auto &scope = channel->context();
    if (!channel->extended() || !channel->active() || scope.project_id != context.task.project ||
        (!scope.task_id.empty() && scope.task_id != context.task.task_id)) {
        notice = "Select the same Workspace project without an unrelated task or shell watch.";
        return false;
    }
    size_t text_bytes;
    try {
        auto packet = workspace_packet(context);
        payload = std::move(packet.wire);
        text_bytes = packet.bytes;
    } catch (const exception &e) {
        notice = e.what();
        return false;
    }
    return start(context.task.conversation, context.revision, context.materials.size(), text_bytes);
}
bool Upload::start(const string &id, int64_t saved_revision, size_t items, size_t text_bytes) {
    packet_id = ui::take(g_uuid_string_random());
    conversation = id;
    revision = saved_revision;
    count = items;
    bytes = text_bytes;
    digest = sha(payload);
    deadline = g_get_monotonic_time() + 60 * G_USEC_PER_SEC;
    state = State::Sending;
    notice = "Waiting for the local coordinator…";
    auto *o = request("workspace_context_begin");
    set(o, "conversation", conversation);
    json_object_set_int_member(o, "revision", revision);
    json_object_set_int_member(o, "bytes", payload.size());
    set(o, "digest", digest);
    return transmit(o);
}
bool Upload::observe(JsonObject *o) {
    if (!busy())
        return false;
    if (expire())
        return true;
    auto type = field(o, "type");
    if (type == "dialogue_history_withdrawn" ||
        (type == "operation_error" && field(o, "operation") == "workspace_context")) {
        clear();
        notice = "The coordinator declined or withdrew this review.";
        return true;
    }
    if ((type != "workspace_context_progress" && type != "workspace_context_review") ||
        field(o, "packet_id") != packet_id || !channel->context().matches(o))
        return false;
    if (type == "workspace_context_progress" && state == State::Sending &&
        number(o, "next_index") == int64_t(sequence) && number(o, "received_bytes") == int64_t(offset)) {
        if (offset == payload.size()) {
            state = State::Checking;
            notice = "Verifying the materials receipt…";
            transmit(request("workspace_context_review"));
        } else {
            auto end = min(offset + 4096, payload.size());
            while (end < payload.size() && (static_cast<unsigned char>(payload[end]) & 0xc0) == 0x80)
                --end;
            auto *chunk = request("workspace_context_chunk");
            json_object_set_int_member(chunk, "index", sequence++);
            set(chunk, "text", payload.substr(offset, end - offset));
            offset = end;
            notice =
                "Preparing locally   " + to_string(offset) + " / " + to_string(payload.size()) + " bytes";
            transmit(chunk);
        }
    } else if (type == "workspace_context_review" && state == State::Checking &&
               field(o, "conversation") == conversation && number(o, "revision") == revision &&
               valid_id(field(o, "review_id")) && field(o, "digest") == digest &&
               number(o, "material_count") == int64_t(count) && number(o, "text_bytes") == int64_t(bytes)) {
        receipt = field(o, "review_id");
        payload.clear();
        state = State::Reviewed;
        notice = "Verified for one question. Send before this review expires.";
    } else
        fail("The materials receipt did not match. Review again.");
    return true;
}
bool Upload::authorize(JsonObject *o, const EvaContext &context) {
    if (expire() || !ready() || !context.matches(o) || !channel->context().matches(o))
        return false;
    set(o, "type", "dialogue_start_workspace");
    set(o, "packet_id", packet_id);
    set(o, "review_id", receipt);
    set(o, "digest", digest);
    clear();
    return true;
}
} // namespace temper::materials
