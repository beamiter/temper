#include "eva_reports.hpp"
#include "ui.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <stdexcept>
#include <utility>

namespace temper {
namespace {
using namespace std;
using namespace ui;
constexpr auto window_key = "temper-retained-reports";
constexpr size_t max_report = 512 * 1024;
constexpr gint64 timeout = 15 * G_USEC_PER_SEC;
enum class Op { idle, catalog, read, review, release, issue, revoke, claim };

void check(bool ok) {
    if (!ok)
        throw invalid_argument("Invalid report response");
}
string field(JsonObject *o, const char *key) {
    auto *node = json_object_get_member(o, key);
    return node && json_node_get_value_type(node) == G_TYPE_STRING ? json_node_get_string(node) : "";
}
void put(JsonObject *o, const char *key, const string &value) {
    json_object_set_string_member(o, key, value.c_str());
}
bool absent(JsonObject *o, const char *key) {
    auto *n = json_object_get_member(o, key);
    return !n || JSON_NODE_HOLDS_NULL(n);
}
size_t number(JsonObject *o, const char *key) {
    auto *n = json_object_get_member(o, key);
    check(n && json_node_get_value_type(n) == G_TYPE_INT64 && json_node_get_int(n) >= 0);
    return json_node_get_int(n);
}
bool hex_string(const string &s, size_t length = 64) {
    return s.size() == length && s.find_first_not_of("0123456789abcdef") == string::npos;
}
bool identifier(const string &s) {
    return !s.empty() && s.size() <= 128 && ranges::all_of(s, [](unsigned char c) {
        return g_ascii_isalnum(c) || c == '_' || c == '-' || c == '.' || c == ':';
    });
}
bool visible_text(const string &s) {
    if (s.empty() || !g_utf8_validate(s.data(), s.size(), nullptr))
        return false;
    bool content = false;
    for (auto *p = s.c_str(); *p; p = g_utf8_next_char(p)) {
        auto c = g_utf8_get_char(p);
        if (g_unichar_iscntrl(c) || g_unichar_type(c) == G_UNICODE_FORMAT || c == 0x2028 || c == 0x2029)
            return false;
        content |= !g_unichar_isspace(c);
    }
    return content;
}
string digest(const string &value) {
    return take(g_compute_checksum_for_data(G_CHECKSUM_SHA256, reinterpret_cast<const guchar *>(value.data()),
                                            value.size()));
}

struct Entry {
    string id, hash, label;
};

// The immutable report may describe its original host before a recovery.
// Bind the reader to the current envelope, not to that historical address.
string verified_text(const string &data, const Entry &entry) {
    check(digest(data) == entry.hash && visible_text(data));
    // JSON-GLib exposes strings via NUL-terminated pointers. An escaped
    // NUL must never turn a different plan ID into the expected one.
    for (size_t i = 0; (i = data.find('\\', i)) != string::npos; i += 2)
        check(data.compare(i, 6, "\\u0000") != 0);
    g_autoptr(JsonParser) parser = json_parser_new();
#if JSON_CHECK_VERSION(1, 10, 0)
    json_parser_set_strict(parser, true);
#endif
    struct Names {
        map<JsonObject *, set<string>> seen;
        bool duplicate = false;
    } keys;
    g_signal_connect(parser, "object-member",
                     G_CALLBACK(+[](JsonParser *, JsonObject *o, const char *name, gpointer p) {
                         auto &keys = *static_cast<Names *>(p);
                         if (!keys.seen[o].insert(name).second)
                             keys.duplicate = true;
                     }),
                     &keys);
    check(json_parser_load_from_data(parser, data.data(), data.size(), nullptr) && !keys.duplicate);
    auto *root = json_parser_get_root(parser);
    check(root && JSON_NODE_HOLDS_OBJECT(root) && field(json_node_get_object(root), "plan_id") == entry.id);
    // Format only structural tokens. Preserve string escapes, exact numbers
    // and escaped terminal controls rather than decoding them into the view.
    string result;
    size_t depth = 0;
    bool quoted = false, escape = false;
    auto newline = [&] {
        result += '\n';
        result.append(depth * 2, ' ');
    };
    for (char ch : data) {
        if (quoted) {
            result += ch;
            if (escape)
                escape = false;
            else if (ch == '\\')
                escape = true;
            else if (ch == '"')
                quoted = false;
        } else if (ch == '{' || ch == '[') {
            check(++depth <= 64);
            result += ch;
            newline();
        } else if (ch == '}' || ch == ']') {
            check(depth > 0);
            --depth;
            newline();
            result += ch;
        } else {
            result += ch;
            if (ch == ',')
                newline();
            else if (ch == ':')
                result += ' ';
            else if (ch == '"')
                quoted = true;
        }
        check(result.size() <= 2 * 1024 * 1024);
    }
    check(!depth && !quoted);
    return result;
}

bool expected(Op op, const string &type) {
    switch (op) {
    case Op::catalog:
        return type == "plan_report_catalog_page" || type == "plan_report_result";
    case Op::read:
        return type == "plan_report_page" || type == "plan_report_result";
    case Op::review:
        return type == "plan_report_release_review" || type == "plan_report_release_result";
    case Op::release:
        return type == "plan_report_release_result";
    case Op::issue:
    case Op::revoke:
    case Op::claim:
        return type == "plan_report_recovery_offer" || type == "plan_report_recovery_result";
    default:
        return false;
    }
}

GtkWindow *find_window(const char *key, EvaChannel *channel) {
    auto *windows = gtk_window_get_toplevels();
    for (guint i = 0; i < g_list_model_get_n_items(windows); ++i) {
        g_autoptr(GtkWindow) window = GTK_WINDOW(g_list_model_get_item(windows, i));
        if (g_object_get_data(G_OBJECT(window), key) == channel)
            return window;
    }
    return nullptr;
}

struct Reports : enable_shared_from_this<Reports> {
    shared_ptr<EvaChannel> channel;
    GtkWindow *window{};
    GtkWidget *load{}, *picker{}, *info{}, *read{}, *review{}, *issue{}, *revoke{}, *claim{}, *input{},
        *offer{}, *status{}, *decision{}, *confirm{};
    GtkTextBuffer *buffer{};
    vector<Entry> entries;
    string catalog, bytes, request_id, release, claim_hash;
    Entry target;
    Op pending = Op::idle, approval = Op::idle;
    unsigned pages{};
    gint64 deadline{};
    bool closed = false, updating = false;
    explicit Reports(shared_ptr<EvaChannel> link) : channel(std::move(link)) {}

    void say(const string &message) { gtk_label_set_text(GTK_LABEL(status), message.c_str()); }
    void show(const string &body) {
        gtk_text_buffer_set_text(buffer, body.data(), body.size());
        GtkTextIter start;
        gtk_text_buffer_get_start_iter(buffer, &start);
        gtk_text_buffer_place_cursor(buffer, &start);
    }
    string scope() const {
        auto &c = channel->context();
        return "Project " + c.project_id + "   ·   Host " + c.host_id + "   ·   Pane " + c.pane_id +
               (c.task_id.empty() ? "" : "   ·   Task " + c.task_id) + "   ·   Revision " +
               to_string(c.revision);
    }
    const Entry *selected() const {
        auto i = gtk_drop_down_get_selected(GTK_DROP_DOWN(picker));
        return i && i <= entries.size() ? &entries[i - 1] : nullptr;
    }
    bool same() const {
        auto *row = selected();
        return row && row->id == target.id && row->hash == target.hash;
    }
    string code() const { return gtk_editable_get_text(GTK_EDITABLE(input)); }

    void render() {
        if (updating || closed)
            return;
        bool ready = pending == Op::idle && approval == Op::idle && channel->reports();
        auto *entry = selected();
        bool chosen = ready && entry && !catalog.empty();
        gtk_widget_set_sensitive(load, ready);
        gtk_widget_set_sensitive(picker, ready && !entries.empty());
        gtk_widget_set_sensitive(read, chosen && !entry->label.empty());
        for (auto *button : {review, issue, revoke})
            gtk_widget_set_sensitive(button, chosen);
        gtk_widget_set_sensitive(input, ready);
        gtk_widget_set_sensitive(claim, ready && hex_string(code(), 32));
        visible(decision, approval != Op::idle);
        visible(offer, *gtk_editable_get_text(GTK_EDITABLE(offer)));
        auto description = entry ? entry->id + "   ·   " +
                                       (entry->label.empty() ? "Unavailable" : entry->label) +
                                       "\nSHA-256   " + entry->hash
                                 : "";
        gtk_label_set_text(GTK_LABEL(info), description.c_str());
    }
    void clear(bool all) {
        updating = true;
        pending = approval = Op::idle;
        target = {};
        release.clear();
        string{}.swap(bytes);
        pages = 0;
        request_id.clear();
        claim_hash.clear();
        gtk_editable_set_text(GTK_EDITABLE(input), "");
        gtk_editable_set_text(GTK_EDITABLE(offer), "");
        show("");
        if (all) {
            entries.clear();
            catalog.clear();
            gtk_drop_down_set_model(GTK_DROP_DOWN(picker), nullptr);
        }
        updating = false;
    }
    void reset(const string &reason) {
        clear(true);
        say(reason);
        render();
    }
    void abandon(const string &reason) {
        // Only release operations can change access without a request ID.
        // Discard a late response across timeout/close without keeping any
        // credentials or report text alive. Read-only requests can retry.
        if (channel->active() && (pending == Op::review || pending == Op::release)) {
            channel->drain_report([op = pending, id = digest(target.id)](JsonObject *reply) {
                auto type = field(reply, "type");
                return expected(op, type) && digest(field(reply, "plan_id")) == id &&
                       (type == "plan_report_release_review" ||
                        field(reply, "action") == (op == Op::review ? "preview" : "release"));
            });
        }
        reset(reason);
    }
    bool expired() {
        if ((pending == Op::idle && approval == Op::idle) || g_get_monotonic_time() < deadline)
            return false;
        abandon("The request or confirmation expired. Reload the catalog.");
        return true;
    }
    void selection() {
        if (updating || closed)
            return;
        if (pending != Op::idle)
            return abandon("The selection changed. Reload the catalog.");
        clear(false);
        auto *entry = selected();
        say(entry && entry->label.empty() ? "Report unavailable. Access can still be managed."
                                          : "Read the selected report or manage its access.");
        render();
    }

    void send(Op action, const char *type, const string &token = {}) {
        auto *body = json_object_new();
        put(body, "type", type);
        json_object_set_object_member(body, "context", channel->context().encode());
        if (action != Op::claim && action != Op::catalog)
            put(body, "plan_id", target.id);
        if (action == Op::catalog) {
            json_object_set_int_member(body, "offset", entries.size());
            if (catalog.empty())
                json_object_set_null_member(body, "catalog_digest");
            else
                put(body, "catalog_digest", catalog);
        } else if (action == Op::read) {
            json_object_set_int_member(body, "offset", bytes.size());
            put(body, "report_digest", target.hash);
        } else if (action == Op::release) {
            put(body, "release_digest", release);
            release.clear();
        } else if (action >= Op::issue) {
            request_id = take(g_uuid_string_random());
            put(body, "request_id", request_id);
            if (action == Op::claim)
                put(body, "code", token);
            else {
                put(body, "report_digest", target.hash);
                put(body, "catalog_digest", catalog);
            }
        }
        pending = action;
        approval = Op::idle;
        render();
        if (!channel->send(body) && !closed)
            reset("Shared Eva is unavailable. Reconnect before trying again.");
    }
    void ask(Op action, const string &explanation, const char *yes) {
        approval = action;
        deadline = g_get_monotonic_time() + 60 * G_USEC_PER_SEC;
        gtk_button_set_label(GTK_BUTTON(confirm), yes);
        string body = explanation + "\n\n" + scope();
        if (action != Op::claim)
            body += "\n\nPlan   " + target.id + "\nReport SHA-256   " + target.hash;
        if (action == Op::release)
            body += "\nRelease digest   " + release;
        show(body);
        say("Check the exact scope and effect before confirming.");
        render();
    }
    void start(Op action) {
        if (closed || !channel->reports() || pending != Op::idle || approval != Op::idle)
            return;
        if (action == Op::review && channel->report_draining())
            return say("Waiting for an earlier reply. Reconnect Shared Eva if it does not arrive.");
        if (action == Op::catalog) {
            reset("Loading retained reports…");
            deadline = g_get_monotonic_time() + timeout;
            return send(action, "plan_report_catalog");
        }
        if (action == Op::claim) {
            if (!hex_string(code(), 32))
                return say("Enter the 32-character lowercase hexadecimal code.");
            claim_hash = digest(code());
            gtk_editable_set_text(GTK_EDITABLE(offer), "");
            return ask(action,
                       "Move the report access from its disconnected owner to this pane in the same project. "
                       "The code will be consumed. This does not transfer the original plan.",
                       "Recover access");
        }
        auto *entry = selected();
        if (!entry || catalog.empty() || (action == Op::read && entry->label.empty()))
            return;
        clear(false);
        target = *entry;
        deadline = g_get_monotonic_time() + timeout;
        if (action == Op::read) {
            say("Reading and verifying the report…");
            send(action, "plan_report_read");
        } else if (action == Op::review) {
            say("Checking retained access…");
            send(action, "plan_report_release_preview");
        } else if (action == Op::issue)
            ask(action,
                "Issue a recovery code for this report. This replaces any previous code. "
                "A holder in this project can take over access after this host disconnects.",
                "Create code");
        else if (action == Op::revoke)
            ask(action, "Revoke any saved recovery code for this report. Access stays in this pane.",
                "Revoke code");
    }
    void decide(bool approve) {
        if (closed || approval == Op::idle || pending != Op::idle || !channel->reports() || expired())
            return;
        if (!approve) {
            clear(false);
            say("Cancelled. No change was requested.");
            return render();
        }
        auto action = approval;
        if (action != Op::claim && !same())
            return reset("Selection changed. Reload the catalog.");
        string token;
        if (action == Op::claim) {
            token = code();
            if (!hex_string(token, 32) || digest(token) != claim_hash)
                return reset("The recovery code changed. Enter it again.");
            gtk_editable_set_text(GTK_EDITABLE(input), "");
            claim_hash.clear();
        }
        deadline = g_get_monotonic_time() + timeout;
        show("");
        say("Waiting for Shared Eva…");
        send(action,
             action == Op::release  ? "plan_report_release"
             : action == Op::issue  ? "plan_report_recovery_export"
             : action == Op::revoke ? "plan_report_recovery_cancel"
                                    : "plan_report_recovery_claim",
             token);
    }

    void catalog_page(JsonObject *reply) {
        auto hash = field(reply, "catalog_digest");
        auto *node = json_object_get_member(reply, "reports");
        check(node && JSON_NODE_HOLDS_ARRAY(node) && number(reply, "offset") == entries.size() &&
              hex_string(hash) && (catalog.empty() || catalog == hash));
        catalog = hash;
        auto *rows = json_node_get_array(node);
        auto n = json_array_get_length(rows);
        check(n <= 8 && (n || entries.empty()) && entries.size() + n <= 128);
        for (guint i = 0; i < n; ++i) {
            auto *item = json_array_get_element(rows, i);
            check(item && JSON_NODE_HOLDS_OBJECT(item));
            auto *o = json_node_get_object(item);
            Entry row{field(o, "plan_id"), field(o, "report_digest"), field(o, "label")};
            auto *available = json_object_get_member(o, "available");
            check(identifier(row.id) && hex_string(row.hash) &&
                  (entries.empty() || entries.back().id < row.id) && available &&
                  json_node_get_value_type(available) == G_TYPE_BOOLEAN);
            if (json_node_get_boolean(available))
                check(visible_text(row.label) && g_utf8_strlen(row.label.c_str(), -1) <= 120);
            else
                check(absent(o, "label"));
            entries.push_back(std::move(row));
        }
        if (!absent(reply, "next_offset")) {
            check(n == 8 && number(reply, "next_offset") == entries.size() && entries.size() < 128);
            return send(Op::catalog, "plan_report_catalog");
        }
        // Publish the list only after the complete ordered page sequence.
        updating = true;
        g_autoptr(GtkStringList) model = gtk_string_list_new(nullptr);
        gtk_string_list_append(model, "Choose a report");
        for (auto &row : entries) {
            auto name = row.label.empty() ? "Unavailable" : row.label;
            if (g_utf8_strlen(name.data(), name.size()) > 31)
                name = take(g_utf8_substring(name.data(), 0, 30)) + "…";
            name += "  ·  " + (row.id.size() > 14 ? row.id.substr(0, 13) + "…" : row.id);
            gtk_string_list_append(model, name.c_str());
        }
        gtk_drop_down_set_model(GTK_DROP_DOWN(picker), G_LIST_MODEL(model));
        gtk_drop_down_set_selected(GTK_DROP_DOWN(picker), 0);
        updating = false;
        say(entries.empty() ? "No retained reports in this pane."
                            : to_string(entries.size()) + " retained. Select a report.");
    }

    void report_page(JsonObject *reply) {
        auto data = field(reply, "data");
        check(same() && field(reply, "plan_id") == target.id && field(reply, "digest") == target.hash &&
              number(reply, "offset") == bytes.size() && !data.empty() && data.size() <= 4096 &&
              g_utf8_validate(data.data(), data.size(), nullptr) &&
              bytes.size() + data.size() <= max_report && ++pages <= 256);
        bytes += data;
        if (!absent(reply, "next_offset")) {
            check(bytes.size() < max_report && number(reply, "next_offset") == bytes.size());
            say("Verifying report · " + to_string(bytes.size()) + " bytes received…");
            return send(Op::read, "plan_report_read");
        }
        show(verified_text(bytes, target));
        string{}.swap(bytes);
        say("Verified against the catalog SHA-256. This report may contain private data.");
    }

    void recovery(JsonObject *reply, Op action, const string &type) {
        auto plan = field(reply, "plan_id");
        if (action != Op::claim)
            check(same() && target.id == plan);
        if (type == "plan_report_recovery_offer") {
            auto value = field(reply, "code");
            check(action == Op::issue && field(reply, "report_digest") == target.hash &&
                  hex_string(value, 32));
            gtk_editable_set_text(GTK_EDITABLE(offer), value.c_str());
            return say("Save this private recovery code now. Changing the selection or closing hides it.");
        }
        check(field(reply, "action") == (action == Op::claim   ? "claim"
                                         : action == Op::issue ? "export"
                                                               : "cancel"));
        auto result = field(reply, "status");
        if (action == Op::claim && result == "report_access_recovered" && identifier(plan))
            return reset("Access recovered in this pane. Load the catalog to view the report.");
        if (action == Op::revoke && result == "report_recovery_cancelled")
            return say("Recovery code revoked. This pane retains access.");
        if (result == "report_recovery_owner_connected")
            return say("Disconnect the owning host before recovering report access.");
        if (result == "report_recovery_catalog_stale")
            return reset("Retained reports changed. Reload the catalog.");
        reset("Recovery unavailable. Check the project, access and code.");
    }

    void receive(JsonObject *reply) try {
        if (closed || !channel->reports() || !channel->context().matches(reply))
            return;
        auto type = field(reply, "type");
        if (type == "retained_plan_report_released") {
            if (identifier(field(reply, "plan_id")) && hex_string(field(reply, "report_digest")))
                abandon("Report access changed in this pane. Reload the catalog.");
            return;
        }
        if (!expected(pending, type))
            return;
        if (pending >= Op::issue && field(reply, "request_id") != request_id)
            return;
        if (g_get_monotonic_time() >= deadline)
            return reset("The request expired. Reload the catalog.");
        auto action = exchange(pending, Op::idle);
        request_id.clear();
        if (type == "plan_report_result") {
            check(number(reply, "offset") == (action == Op::catalog ? entries.size() : bytes.size()) &&
                  (action == Op::catalog ? absent(reply, "plan_id") : field(reply, "plan_id") == target.id));
            return reset("Report data unavailable or changed. Reload the catalog.");
        }
        if (action == Op::catalog)
            catalog_page(reply);
        else if (action == Op::read)
            report_page(reply);
        else if (action == Op::review || action == Op::release) {
            check(same() && field(reply, "plan_id") == target.id);
            if (type == "plan_report_release_review") {
                release = field(reply, "release_digest");
                check(hex_string(release) && field(reply, "report_digest") == target.hash);
                ask(Op::release,
                    "Release this pane’s retained access and invalidate its recovery code. "
                    "The sealed report stays in the archive. You will no longer be able to read it from this "
                    "pane.",
                    "Release access");
            } else {
                check(field(reply, "action") == (action == Op::review ? "preview" : "release"));
                if (action == Op::release && field(reply, "status") == "plan_report_access_released")
                    return reset("Report access released for this pane.");
                return reset("Access could not be released. Reload and review it again.");
            }
        } else
            recovery(reply, action, type);
        render();
    } catch (const invalid_argument &) {
        reset("Report data failed verification. Reload the catalog.");
    }

    void build(GtkWindow *parent) {
        auto self = shared_from_this();
        auto *body = pad(column(9), 15);
        window = dialog(parent, "Shared Eva · Retained reports", 740, 600, body);
        g_object_set_data(G_OBJECT(window), window_key, channel.get());
        auto add_note = [&](const string &text) {
            auto *note = add(body, label(text));
            gtk_label_set_ellipsize(GTK_LABEL(note), PANGO_ELLIPSIZE_NONE);
            gtk_label_set_wrap(GTK_LABEL(note), true);
            gtk_label_set_wrap_mode(GTK_LABEL(note), PANGO_WRAP_WORD_CHAR);
            return note;
        };
        add_note(scope());
        auto *bar = add(body, row());
        load = add(bar, button("Load catalog", [self] { self->start(Op::catalog); }));
        picker = add(bar, expand(gtk_drop_down_new(nullptr, nullptr)));
        gtk_drop_down_set_enable_search(GTK_DROP_DOWN(picker), true);
        info = add_note("");
        auto *actions = add(body, row());
        read = add(actions, button("Read report", [self] { self->start(Op::read); }));
        review = add(actions, button("Review release", [self] { self->start(Op::review); }));
        issue = add(actions, button("Create recovery code…", [self] { self->start(Op::issue); }));
        revoke = add(actions, button("Revoke recovery code…", [self] { self->start(Op::revoke); }));
        auto *view = gtk_text_view_new();
        gtk_text_view_set_editable(GTK_TEXT_VIEW(view), false);
        gtk_text_view_set_monospace(GTK_TEXT_VIEW(view), true);
        gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_CHAR);
        buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
        gtk_text_buffer_set_enable_undo(buffer, false);
        add(body, scroll(view));
        offer = add(body, gtk_entry_new());
        gtk_widget_set_name(offer, "temper-report-offer");
        gtk_editable_set_editable(GTK_EDITABLE(offer), false);
        gtk_editable_set_enable_undo(GTK_EDITABLE(offer), false);
        auto *restore = add(body, row());
        input = add(restore, expand(gtk_entry_new()));
        gtk_widget_set_name(input, "temper-report-code");
        gtk_entry_set_placeholder_text(GTK_ENTRY(input), "Saved report recovery code");
        gtk_entry_set_visibility(GTK_ENTRY(input), false);
        gtk_entry_set_input_purpose(GTK_ENTRY(input), GTK_INPUT_PURPOSE_PASSWORD);
        gtk_editable_set_enable_undo(GTK_EDITABLE(input), false);
        gtk_entry_set_max_length(GTK_ENTRY(input), 128);
        claim = add(restore, button("Recover access…", [self] { self->start(Op::claim); }));
        status =
            add_note("Load this pane’s retained reports or enter a recovery code from the same project.");
        decision = add(body, row());
        add(decision, button("Cancel", [self] { self->decide(false); }));
        confirm = add(decision, button("Confirm", [self] { self->decide(true); }));
        connect(input, "changed", [self] { self->render(); });
        g_signal_connect(picker, "notify::selected", G_CALLBACK(+[](GObject *, GParamSpec *, gpointer p) {
                             static_cast<Reports *>(p)->selection();
                         }),
                         this);
        connect(GTK_WIDGET(window), "unrealize", [self] {
            self->closed = true;
            self->abandon("");
        });
        render();
        gtk_window_present(window);
    }
};
} // namespace

void eva_reports(GtkWindow *parent, shared_ptr<EvaChannel> channel) {
    if (!channel || !channel->reports())
        return;
    auto &context = channel->context();
    if (!identifier(context.host_id) || !identifier(context.pane_id) || !identifier(context.project_id) ||
        (!context.task_id.empty() && !identifier(context.task_id)) || !context.revision)
        return;
    if (auto *existing = find_window(window_key, channel.get()))
        return gtk_window_present(existing);
    auto panel = make_shared<Reports>(channel);
    panel->build(parent);
    using Weak = weak_ptr<Reports>;
    channel->listen(panel->window, [weak = Weak(panel)](JsonObject *reply) {
        if (auto self = weak.lock())
            self->receive(reply);
    });
    g_timeout_add_full(
        G_PRIORITY_DEFAULT, 250,
        [](gpointer p) -> gboolean {
            auto self = static_cast<Weak *>(p)->lock();
            if (!self || self->closed)
                return G_SOURCE_REMOVE;
            self->expired();
            return G_SOURCE_CONTINUE;
        },
        new Weak(panel), [](gpointer p) { delete static_cast<Weak *>(p); });
}
} // namespace temper
