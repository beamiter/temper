#include "remote.hpp"
#include "ui.hpp"
#include <algorithm>
#include <json-glib/json-glib.h>
#include <memory>
#include <sstream>

namespace temper {
using namespace std;
using namespace ui;
namespace {
JsonNode *member(JsonObject *object, const char *key) {
    return object ? json_object_get_member(object, key) : nullptr;
}
JsonObject *nested(JsonObject *object, const char *key) {
    auto *node = member(object, key);
    return node && JSON_NODE_HOLDS_OBJECT(node) ? json_node_get_object(node) : nullptr;
}
string field(JsonObject *object, const char *key) {
    auto *node = member(object, key);
    if (!node || json_node_get_value_type(node) != G_TYPE_STRING)
        return {};
    auto *text = json_node_get_string(node);
    if (!text || strlen(text) > 512)
        return {};
    for (auto *c = text; *c; c = g_utf8_next_char(c))
        if (g_unichar_iscntrl(g_utf8_get_char(c)))
            return {};
    return text;
}
optional<uint32_t> unsigned_value(JsonNode *node) {
    if (!node || json_node_get_value_type(node) != G_TYPE_INT64)
        return nullopt;
    auto n = json_node_get_int(node);
    if (n < 0 || n > G_MAXUINT32)
        return nullopt;
    return uint32_t(n);
}
uint32_t number(JsonObject *object, const char *key) {
    return unsigned_value(member(object, key)).value_or(0);
}
string quote(const string &value) {
    auto *node = json_node_new(JSON_NODE_VALUE);
    json_node_set_string(node, value.c_str());
    auto text = take(json_to_string(node, false));
    json_node_free(node);
    return text;
}
} // namespace
// Only accept complete line-delimited protocol v1 events from jwm-remote.
// Session identifiers are opaque and stay in memory for source switching.
optional<ViewerUpdate> parse_viewer_event(const string &line) {
    if (line.empty() || line.size() >= 65536 || line.find('\0') != string::npos)
        return nullopt;
    unique_ptr<JsonParser, decltype(&g_object_unref)> parser(json_parser_new(), g_object_unref);
    if (!json_parser_load_from_data(parser.get(), line.data(), line.size(), nullptr))
        return nullopt;
    auto *root = json_parser_get_root(parser.get());
    if (!root || !JSON_NODE_HOLDS_OBJECT(root))
        return nullopt;
    auto *object = json_node_get_object(root);
    if (number(object, "protocol") != 1)
        return nullopt;
    ViewerUpdate update;
    auto event = field(object, "event");
    if (event == "command_result") {
        auto *result = member(object, "accepted");
        if (!result || json_node_get_value_type(result) != G_TYPE_BOOLEAN)
            return nullopt;
        if (!json_node_get_boolean(result))
            update.detail = "Viewer rejected the command. Check the current source.";
        return update;
    }
    update.state = field(object, "state");
    if (event != "snapshot" || update.state.empty())
        return nullopt;
    if (auto *error = nested(object, "failure"))
        update.detail = field(error, "category");
    if (auto *catalog = nested(object, "catalog")) {
        update.current = number(catalog, "source_id");
        update.session = field(catalog, "session_id");
        update.epoch = field(catalog, "source_epoch");
        auto *entries = member(catalog, "entries");
        if (entries && JSON_NODE_HOLDS_ARRAY(entries) && !update.session.empty() && !update.epoch.empty()) {
            auto *a = json_node_get_array(entries);
            for (guint i = 0; i < min(128u, json_array_get_length(a)); ++i) {
                auto *n = json_array_get_element(a, i);
                if (!JSON_NODE_HOLDS_OBJECT(n))
                    continue;
                auto *entry = json_node_get_object(n);
                auto label = field(entry, "label");
                if (auto id = unsigned_value(member(entry, "source_id")); id && !label.empty())
                    update.sources.push_back({*id, label});
            }
        }
    }
    if (auto *metrics = nested(object, "metrics"); metrics && update.detail.empty()) {
        auto *frame = nested(metrics, "last_decoded_frame");
        ostringstream out;
        out << field(frame, "codec") << "  ";
        if (auto *size = member(frame, "encoded_dimensions"); size && JSON_NODE_HOLDS_ARRAY(size)) {
            auto *dims = json_node_get_array(size);
            if (json_array_get_length(dims) == 2) {
                auto w = unsigned_value(json_array_get_element(dims, 0));
                auto h = unsigned_value(json_array_get_element(dims, 1));
                if (w && h)
                    out << *w << " × " << *h << "   ";
            }
        }
        auto *elapsed = member(metrics, "window_ms");
        auto kind = elapsed ? json_node_get_value_type(elapsed) : G_TYPE_INVALID;
        auto ms = (kind == G_TYPE_INT64 || kind == G_TYPE_DOUBLE) ? json_node_get_double(elapsed) : 0.;
        if (ms > 0)
            out << number(metrics, "presented_frames") * 1000. / ms << " fps";
        update.detail = out.str();
    }
    return update;
}

namespace {
struct Viewer {
    GtkWidget *options{}, *address{}, *key{}, *backend{}, *scale{}, *control{}, *retry{}, *start{}, *stop{},
        *status{}, *metrics{}, *sources{}, *change{}, *release{};
    GSubprocess *child = nullptr;
    guint timer = 0;
    uint32_t request = 0;
    string pending;
    ViewerUpdate latest;
    ~Viewer() { disconnect(); }
    void message(const string &text) { gtk_label_set_text(GTK_LABEL(status), text.c_str()); }
    void sensitivity() {
        gtk_widget_set_sensitive(options, !child);
        gtk_widget_set_sensitive(start, !child);
        gtk_widget_set_sensitive(stop, child != nullptr);
        gtk_widget_set_sensitive(change, child && !latest.sources.empty());
        gtk_widget_set_sensitive(release, child && gtk_check_button_get_active(GTK_CHECK_BUTTON(control)));
    }
    void disconnect() {
        if (timer) {
            g_source_remove(timer);
            timer = 0;
        }
        if (!child)
            return;
        g_output_stream_close(g_subprocess_get_stdin_pipe(child), nullptr, nullptr);
        // EOF tells the helper to detach and release any input grab. Bound
        // teardown in case a helper stops responding.
        g_subprocess_wait_async(
            child, nullptr,
            [](GObject *obj, GAsyncResult *res, gpointer) {
                g_subprocess_wait_finish(G_SUBPROCESS(obj), res, nullptr);
                g_object_set_data(obj, "finished", GINT_TO_POINTER(1));
            },
            nullptr);
        g_timeout_add_seconds_full(
            G_PRIORITY_DEFAULT, 8,
            [](void *data) -> gboolean {
                if (!g_object_get_data(G_OBJECT(data), "finished"))
                    g_subprocess_force_exit(G_SUBPROCESS(data));
                return G_SOURCE_REMOVE;
            },
            child, g_object_unref);
        child = nullptr;
        latest = {};
        pending.clear();
    }
    void finish(const string &info) {
        disconnect();
        message(info);
        gtk_label_set_text(GTK_LABEL(metrics), "");
        gtk_drop_down_set_model(GTK_DROP_DOWN(sources), nullptr);
        sensitivity();
    }
    void send(bool switch_source) {
        if (!child)
            return;
        auto text = string("{\"request\":") + to_string(++request);
        if (switch_source) {
            auto i = gtk_drop_down_get_selected(GTK_DROP_DOWN(sources));
            if (i >= latest.sources.size())
                return;
            text += ",\"command\":\"select_source\",\"selection\":{\"session_id\":" + quote(latest.session) +
                    ",\"source_epoch\":" + quote(latest.epoch) +
                    ",\"source_id\":" + to_string(latest.sources[i].id) + "}";
        } else
            text += ",\"command\":\"release_input\"";
        text += "}\n";
        auto *stream = G_POLLABLE_OUTPUT_STREAM(g_subprocess_get_stdin_pipe(child));
        if (g_pollable_output_stream_write_nonblocking(stream, text.data(), text.size(), nullptr, nullptr) !=
            gssize(text.size()))
            finish("Could not contact the viewer");
    }
    bool poll() {
        auto *stream = G_POLLABLE_INPUT_STREAM(g_subprocess_get_stdout_pipe(child));
        char buffer[8192];
        for (int pass = 0; pass < 16 && g_pollable_input_stream_is_readable(stream); ++pass) {
            GError *error = nullptr;
            auto n = g_pollable_input_stream_read_nonblocking(stream, buffer, sizeof buffer, nullptr, &error);
            bool transient = g_error_matches(error, G_IO_ERROR, G_IO_ERROR_WOULD_BLOCK);
            g_clear_error(&error);
            if (transient)
                break;
            if (n <= 0) {
                finish("Viewer closed");
                return false;
            }
            pending.append(buffer, n);
            while (true) {
                auto end = pending.find('\n');
                if (end == string::npos)
                    break;
                auto update = parse_viewer_event(pending.substr(0, end));
                pending.erase(0, end + 1);
                if (!update) {
                    finish("Incompatible jwm-remote session protocol");
                    return false;
                }
                if (update->state.empty()) {
                    if (!update->detail.empty())
                        message(update->detail);
                    continue;
                }
                message(update->state);
                gtk_label_set_text(GTK_LABEL(metrics), update->detail.c_str());
                if (update->sources != latest.sources || update->session != latest.session ||
                    update->epoch != latest.epoch || update->current != latest.current) {
                    auto *model = gtk_string_list_new(nullptr);
                    guint selected = 0;
                    for (guint i = 0; i < update->sources.size(); ++i) {
                        gtk_string_list_append(model, update->sources[i].label.c_str());
                        if (update->sources[i].id == update->current)
                            selected = i;
                    }
                    gtk_drop_down_set_model(GTK_DROP_DOWN(sources), G_LIST_MODEL(model));
                    gtk_drop_down_set_selected(GTK_DROP_DOWN(sources), selected);
                    g_object_unref(model);
                }
                latest = std::move(*update);
                sensitivity();
            }
            if (pending.size() >= 65536) {
                finish("Invalid viewer event");
                return false;
            }
        }
        return true;
    }
    void launch() {
        auto host = string(gtk_editable_get_text(GTK_EDITABLE(address)));
        auto path = gtk_editable_get_text(GTK_EDITABLE(key));
        if (host.empty() || host.size() > 1024 || host.find_first_of(" \n\r\t") != string::npos)
            return message("Enter a host address");
        auto wayland = gtk_drop_down_get_selected(GTK_DROP_DOWN(backend)) == 1;
        auto input = gtk_check_button_get_active(GTK_CHECK_BUTTON(control));
        constexpr const char *scales[] = {"auto", "cpu", "gpu"};
        vector<const char *> args = {
            "jwm-remote",       "session",
            "--viewer-backend", wayland ? "wayland" : "x11",
            "--scaling",        scales[min(2u, gtk_drop_down_get_selected(GTK_DROP_DOWN(scale)))]};
        if (*path)
            args.insert(args.end(), {"--key-file", path});
        if (input)
            args.push_back("--control");
        if (!input && !wayland && gtk_check_button_get_active(GTK_CHECK_BUTTON(retry)))
            args.insert(args.end(), {"--reconnect-attempts", "3"});
        args.insert(args.end(), {"--", host.c_str(), nullptr});
        child = g_subprocess_newv(args.data(),
                                  GSubprocessFlags(G_SUBPROCESS_FLAGS_STDIN_PIPE |
                                                   G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                                   G_SUBPROCESS_FLAGS_STDERR_SILENCE),
                                  nullptr);
        if (!child)
            return message("Install jwm-remote with session support");
        gtk_widget_grab_focus(start);
        message("Connecting…");
        sensitivity();
        timer = g_timeout_add(
            100, [](void *data) -> gboolean { return static_cast<Viewer *>(data)->poll(); }, this);
    }
};
} // namespace
void remote_desktop(GtkWindow *parent) {
    auto *form = pad(column(12), 18);
    auto *win = dialog(parent, "Remote desktop · JWM", 560, -1, form);
    auto *panel = new Viewer;
    g_object_set_data_full(G_OBJECT(win), "panel", panel,
                           [](gpointer p) { delete static_cast<Viewer *>(p); });
    panel->options = add(form, column(8));
    auto entry = [&](const char *placeholder) {
        auto *field = add(panel->options, gtk_entry_new());
        gtk_entry_set_placeholder_text(GTK_ENTRY(field), placeholder);
        return field;
    };
    panel->address = entry("Host address");
    panel->key = entry("Optional JWM key file path");
    auto *menu = add(panel->options, row());
    const char *systems[] = {"X11", "Wayland", nullptr};
    const char *scales[] = {"Auto", "CPU", "GPU", nullptr};
    panel->backend = add(menu, expand(gtk_drop_down_new_from_strings(systems)));
    panel->scale = add(menu, expand(gtk_drop_down_new_from_strings(scales)));
    panel->control =
        add(panel->options, gtk_check_button_new_with_label("Request keyboard and mouse access from host"));
    panel->retry = add(panel->options,
                       gtk_check_button_new_with_label("Retry view-only X11 connections up to three times"));
    add(form, label("Clipboard sharing is off. Closing this panel disconnects the viewer.", "muted"));
    auto *controls = add(form, row());
    panel->start = add(controls, styled(button("Connect", [panel] { panel->launch(); }), "suggested-action"));
    panel->release = add(controls, button("Release input", [panel] { panel->send(false); }));
    panel->stop = add(controls, button("Disconnect", [panel] { panel->finish("Disconnected"); }));
    auto *sources = add(form, row());
    panel->sources = add(sources, expand(gtk_drop_down_new(nullptr, nullptr)));
    panel->change = add(sources, button("Switch source", [panel] { panel->send(true); }));
    panel->status = add(form, label("Disconnected"));
    panel->metrics = add(form, label("", "caption"));
    panel->sensitivity();
    gtk_window_present(win);
}
} // namespace temper
