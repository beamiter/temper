#include "remote.hpp"
#include "remote_embed.hpp"
#include "ui.hpp"
#include <algorithm>
#include <charconv>
#include <iomanip>
#include <json-glib/json-glib.h>
#include <memory>
#include <sstream>

namespace temper {
using namespace std;
using namespace ui;
namespace {
constexpr const char *modes[] = {"text", "text-images", "all"};
constexpr const char *mode_labels[] = {"Text", "Text and images", "Text, images and files", nullptr};
constexpr const char *directions[] = {"from-host", "to-host", "both"};
constexpr const char *direction_labels[] = {"From host", "To host", "Both ways", nullptr};
constexpr auto file_limit = "2147483648";
bool enabled(GtkWidget *button) {
    return gtk_check_button_get_active(GTK_CHECK_BUTTON(button));
}
guint selected(GtkWidget *menu) {
    auto index = gtk_drop_down_get_selected(GTK_DROP_DOWN(menu));
    return index < 3 ? index : 0;
}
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
bool flag(JsonObject *object, const char *key) {
    auto *value = member(object, key);
    return value && json_node_get_value_type(value) == G_TYPE_BOOLEAN && json_node_get_boolean(value);
}
// Counts are decimal strings in protocol v1, including values larger than INT64_MAX.
string bytes(JsonObject *object, const char *key) {
    auto text = field(object, key);
    uint64_t value{};
    auto end = text.data() + text.size();
    auto result = from_chars(text.data(), end, value);
    return result.ec == errc{} && result.ptr == end ? to_string(value) : "";
}
string clipboard_status(JsonObject *object) {
    if (!object)
        return {};
    auto mode = field(object, "mode"), direction = field(object, "direction");
    auto limit = bytes(object, "file_limit_bytes");
    if (limit.empty())
        return {};
    if (mode.empty() && direction.empty())
        return "Clipboard off";
    auto m = find(begin(modes), end(modes), mode);
    auto d = find(begin(directions), end(directions), direction);
    if (m == end(modes) || d == end(directions))
        return {};
    string text = string("Clipboard · ") + mode_labels[m - modes] + " · " + direction_labels[d - directions];
    if (mode == "all")
        text += " · File limit " + (limit == file_limit ? "2 GiB" : limit + " bytes");
    if (auto *transfer = nested(object, "transfer")) {
        auto kind = field(transfer, "kind"), way = field(transfer, "direction");
        auto done = bytes(transfer, "bytes_processed"), total = bytes(transfer, "total_bytes");
        if ((kind == "image" || kind == "files") && (way == "from-host" || way == "to-host") &&
            !done.empty() && !total.empty()) {
            text += way == "from-host" ? "\nReceiving " : "\nSending ";
            text += kind + " · " + done + " / " + total + " bytes processed";
        }
    }
    return text;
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
    auto wayland = field(object, "wayland_input");
    auto managed = flag(object, "wayland_source_control");
    if (update.state == "viewing" || update.state == "waiting_for_presentation")
        update.clipboard = clipboard_status(nested(object, "clipboard"));
    if (update.state == "viewing") {
        update.can_release = flag(object, "input_grabbed") || wayland == "active";
        update.can_request = wayland == "available" && managed;
        if (wayland == "active")
            update.input = managed ? "Wayland input authorized" : "Wayland input authorized · Fixed source";
        else if (wayland == "pending")
            update.input = "Waiting for Wayland input authorization…";
        else if (wayland == "releasing")
            update.input = "Releasing Wayland input…";
        else if (update.can_release)
            update.input = "Input captured · Move out of the image to release";
        else if (wayland.empty() && member(object, "input_grabbed") &&
                 json_node_get_value_type(member(object, "input_grabbed")) == G_TYPE_BOOLEAN)
            update.input = "Click the viewer to take control";
        else
            update.input = "Viewing only";
    }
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
                if (auto id = unsigned_value(member(entry, "source_id"));
                    id && !label.empty() && (wayland.empty() || managed || *id == update.current))
                    update.sources.push_back({*id, label});
            }
        }
    }
    if (auto *metrics = nested(object, "metrics"); metrics && update.detail.empty()) {
        auto *frame = nested(metrics, "last_decoded_frame");
        auto *epoch = member(frame, "source_epoch");
        if ((member(metrics, "session_id") && field(metrics, "session_id") != update.session) ||
            (epoch && (json_node_get_value_type(epoch) != G_TYPE_INT64 ||
                       to_string(json_node_get_int(epoch)) != update.epoch)))
            return update;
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
        auto timing = [&](const char *name, const char *caption) {
            auto *mean = member(nested(metrics, name), "mean");
            auto type = mean ? json_node_get_value_type(mean) : G_TYPE_INVALID;
            if (type == G_TYPE_DOUBLE || type == G_TYPE_INT64)
                out << " · " << caption << " " << fixed << setprecision(1) << json_node_get_double(mean)
                    << " ms";
        };
        timing("decode_ms", "Decode");
        timing("presentation_completion_ms", "Display");
        auto path = field(metrics, "last_presentation_path");
        if (!path.empty())
            out << " · " << path;
        update.detail = out.str();
    }
    return update;
}

namespace {
struct Viewer {
    GtkWidget *options{}, *address{}, *key{}, *backend{}, *scale{}, *control{}, *retry{}, *start{}, *stop{},
        *status{}, *metrics{}, *sources{}, *change{}, *release{}, *ask{}, *input_status{}, *gestures{},
        *clipboard{}, *clipboard_options{}, *mode{}, *direction{}, *warning{}, *summary{}, *embed{}, *area{};
    RemoteEmbed holder;
    GSubprocess *child = nullptr;
    guint timer = 0;
    uint32_t request = 0;
    string pending;
    ViewerUpdate latest;
    ~Viewer() { disconnect(); }
    void message(const string &text) { gtk_label_set_text(GTK_LABEL(status), text.c_str()); }
    void refresh_options() {
        bool x11 = selected(backend) == 0;
        bool reconnect = x11 && !enabled(control) && !enabled(clipboard);
        bool can_gesture = !x11 && enabled(control);
        visible(gestures, can_gesture);
        visible(retry, reconnect);
        if (!reconnect)
            gtk_check_button_set_active(GTK_CHECK_BUTTON(retry), false);
        if (!can_gesture)
            gtk_check_button_set_active(GTK_CHECK_BUTTON(gestures), false);
        visible(embed, x11 && RemoteEmbed::available(area));
        visible(clipboard, x11);
        visible(clipboard_options, x11 && enabled(clipboard) && !child);
        string text = "The host must allow clipboard sharing.";
        if (selected(mode) == 2)
            text += " File limit 2 GiB.";
        if (selected(direction) != 0)
            text += " Sending can share your current local clipboard.";
        gtk_label_set_text(GTK_LABEL(warning), text.c_str());
    }
    void sensitivity() {
        gtk_widget_set_sensitive(options, !child);
        bool embedded = child && enabled(embed) && selected(backend) == 0;
        visible(options, !embedded);
        visible(area, embedded);
        gtk_widget_set_sensitive(start, !child);
        gtk_widget_set_sensitive(stop, child != nullptr);
        bool switchable = child && latest.sources.size() > 1;
        gtk_widget_set_sensitive(change, switchable);
        gtk_widget_set_sensitive(sources, switchable);
        bool requestable = child && enabled(control) && selected(backend) == 1 && latest.can_request &&
                           any_of(latest.sources.begin(), latest.sources.end(),
                                  [&](auto &item) { return item.id == latest.current; });
        visible(ask, requestable);
        gtk_widget_set_sensitive(ask, requestable);
        visible(release, !requestable);
        gtk_widget_set_sensitive(release, child && latest.can_release);
        visible(summary, child && enabled(clipboard));
        gtk_label_set_text(GTK_LABEL(summary), latest.clipboard.empty() ? "Clipboard status unavailable"
                                                                        : latest.clipboard.c_str());
        gtk_label_set_text(GTK_LABEL(input_status), latest.input.c_str());
        visible(input_status, !latest.input.empty());
    }
    void disconnect() {
        if (timer) {
            g_source_remove(timer);
            timer = 0;
        }
        if (!child)
            return;
        g_output_stream_close(g_subprocess_get_stdin_pipe(child), nullptr, nullptr);
        holder.close();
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
        for (auto *option : {control, clipboard, retry})
            gtk_check_button_set_active(GTK_CHECK_BUTTON(option), false);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(mode), 0);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(direction), 0);
        message(info);
        gtk_label_set_text(GTK_LABEL(metrics), "");
        gtk_drop_down_set_model(GTK_DROP_DOWN(sources), nullptr);
        refresh_options();
        sensitivity();
    }
    void send(GtkWidget *action) {
        if (!child || !gtk_widget_is_sensitive(action))
            return;
        auto text = string("{\"request\":") + to_string(++request);
        if (action != release) {
            // Input authorization applies only to the currently presented source.
            auto id = latest.current;
            if (action == change) {
                auto i = gtk_drop_down_get_selected(GTK_DROP_DOWN(sources));
                if (i >= latest.sources.size())
                    return;
                id = latest.sources[i].id;
            }
            text += action == ask ? ",\"command\":\"request_input\"" : ",\"command\":\"select_source\"";
            text += ",\"selection\":{\"session_id\":" + quote(latest.session) +
                    ",\"source_epoch\":" + quote(latest.epoch) + ",\"source_id\":" + to_string(id) + "}";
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
        if (child)
            return;
        auto host = string(gtk_editable_get_text(GTK_EDITABLE(address)));
        auto path = gtk_editable_get_text(GTK_EDITABLE(key));
        if (host.empty() || host.size() > 1024 || host.find_first_of(" \n\r\t") != string::npos)
            return message("Enter a host address");
        bool wayland = selected(backend) == 1;
        bool input = enabled(control);
        bool share = !wayland && enabled(clipboard);
        constexpr const char *scales[] = {"auto", "cpu", "gpu"};
        vector<const char *> args = {"jwm-remote",       "session",
                                     "--viewer-backend", wayland ? "wayland" : "x11",
                                     "--scaling",        scales[selected(scale)]};
        if (*path)
            args.insert(args.end(), {"--key-file", path});
        if (input)
            args.push_back("--control");
        if (!input && !wayland && !share && enabled(retry))
            args.insert(args.end(), {"--reconnect-attempts", "3"});
        if (wayland && input && enabled(gestures))
            args.push_back("--wayland-gestures");
        if (share) {
            args.insert(args.end(), {"--clipboard", "--clipboard-mode", modes[selected(mode)],
                                     "--clipboard-direction", directions[selected(direction)],
                                     "--clipboard-file-limit", selected(mode) == 2 ? file_limit : "0"});
        }
        string xid;
        if (!wayland && enabled(embed)) {
            if (!holder.open(area))
                return message("Cannot create an embedded X11 viewer on this display");
            xid = holder.xid();
            args.insert(args.end(), {"--display", gdk_display_get_name(gtk_widget_get_display(area)),
                                     "--x11-parent-window", xid.c_str()});
        }
        args.insert(args.end(), {"--", host.c_str(), nullptr});
        child = g_subprocess_newv(args.data(),
                                  GSubprocessFlags(G_SUBPROCESS_FLAGS_STDIN_PIPE |
                                                   G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                                   G_SUBPROCESS_FLAGS_STDERR_SILENCE),
                                  nullptr);
        if (!child) {
            holder.close();
            return message("Install jwm-remote with session support");
        }
        message("Connecting…");
        gtk_widget_grab_focus(start);
        refresh_options();
        sensitivity();
        gtk_widget_grab_focus(stop);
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
    panel->gestures = add(panel->options, gtk_check_button_new_with_label("Modifier clicks and dragging"));
    panel->embed = add(panel->options, gtk_check_button_new_with_label("Embed X11 viewer in this panel"));
    panel->clipboard = add(panel->options, gtk_check_button_new_with_label("Share clipboard"));
    panel->clipboard_options = add(panel->options, column());
    auto *sharing = add(panel->clipboard_options, row());
    panel->mode = add(sharing, expand(gtk_drop_down_new_from_strings(mode_labels)));
    panel->direction = add(sharing, expand(gtk_drop_down_new_from_strings(direction_labels)));
    gtk_widget_set_tooltip_text(panel->mode, "Clipboard content");
    gtk_widget_set_tooltip_text(panel->direction, "Clipboard direction");
    panel->warning = add(panel->clipboard_options, label("", "muted"));
    gtk_label_set_ellipsize(GTK_LABEL(panel->warning), PANGO_ELLIPSIZE_NONE);
    gtk_label_set_wrap(GTK_LABEL(panel->warning), true);
    gtk_label_set_max_width_chars(GTK_LABEL(panel->warning), 60);
    panel->retry = add(panel->options,
                       gtk_check_button_new_with_label("Retry view-only X11 connections up to three times"));
    add(form, label("Closing this panel disconnects the viewer.", "muted"));
    auto *controls = add(form, row());
    panel->start = add(controls, styled(button("Connect", [panel] { panel->launch(); }), "suggested-action"));
    panel->release = add(controls, button("Release input", [panel] { panel->send(panel->release); }));
    panel->ask = add(controls, button("Request input", [panel] { panel->send(panel->ask); }));
    panel->stop = add(controls, button("Disconnect", [panel] { panel->finish("Disconnected"); }));
    auto *sources = add(form, row());
    panel->sources = add(sources, expand(gtk_drop_down_new(nullptr, nullptr)));
    panel->change = add(sources, button("Switch source", [panel] { panel->send(panel->change); }));
    auto *status = add(form, row(12));
    panel->status = add(status, label("Disconnected"));
    panel->input_status = add(status, expand(label("", "muted")));
    panel->metrics = add(form, label("", "caption"));
    panel->summary = add(form, label("", "caption"));
    panel->area = add(form, expand(gtk_drawing_area_new(), true));
    gtk_widget_set_size_request(panel->area, 520, 292);
    for (auto *option : {panel->backend, panel->mode, panel->direction}) {
        g_signal_connect(option, "notify::selected",
                         G_CALLBACK(+[](GtkWidget *widget, GParamSpec *, gpointer p) {
                             auto *viewer = static_cast<Viewer *>(p);
                             if (widget == viewer->backend) {
                                 gtk_check_button_set_active(GTK_CHECK_BUTTON(viewer->control), false);
                                 gtk_check_button_set_active(GTK_CHECK_BUTTON(viewer->clipboard), false);
                                 gtk_check_button_set_active(GTK_CHECK_BUTTON(viewer->embed), false);
                             }
                             viewer->refresh_options();
                         }),
                         panel);
    }
    for (auto *option : {panel->control, panel->clipboard})
        connect(option, "toggled", [panel] { panel->refresh_options(); });
    connect(panel->address, "activate", [panel] { panel->launch(); });
    connect(GTK_WIDGET(win), "unrealize", [panel] { panel->disconnect(); });
    panel->refresh_options();
    panel->sensitivity();
    gtk_window_present(win);
}
} // namespace temper
