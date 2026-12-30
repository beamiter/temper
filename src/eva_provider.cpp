// Public provider settings only. The companion coordinator owns all requests
// to providers and is the only process that can resolve a credential.
#include "eva_provider.hpp"
#include "ui.hpp"
#include <algorithm>
#include <array>
#include <optional>
#include <string_view>

namespace temper {
namespace {
using namespace std;
using namespace ui;
constexpr auto key = "temper-eva-provider";
constexpr array<string_view, 3> modes{"local", "on_demand", "limited"};
constexpr array<string_view, 3> titles{"Local companion", "Cloud on demand", "Limited proactive suggestions"};
constexpr array<string_view, 3> roles{"fast", "work", "deep"};
constexpr array<string_view, 3> names{"Quick answer", "Work", "Deep analysis"};

string field(JsonObject *o, const char *name) {
    auto *n = json_object_get_member(o, name);
    return n && json_node_get_value_type(n) == G_TYPE_STRING ? json_node_get_string(n) : "";
}
optional<uint64_t> number(JsonObject *o, const char *key) {
    auto *n = json_object_get_member(o, key);
    if (!n || json_node_get_value_type(n) != G_TYPE_INT64 || json_node_get_int(n) < 0)
        return {};
    return json_node_get_int(n);
}
bool empty_field(JsonObject *o, const char *key) {
    auto *n = json_object_get_member(o, key);
    return !n || JSON_NODE_HOLDS_NULL(n);
}
string usd(uint64_t value) {
    auto decimal = to_string(1000000 + value % 1000000).substr(1);
    while (decimal.size() > 2 && decimal.back() == '0')
        decimal.pop_back();
    return "$" + to_string(value / 1000000) + "." + decimal;
}
int index_of(const array<string_view, 3> &keys, const string &s) {
    auto it = ranges::find(keys, s);
    return it == keys.end() ? -1 : int(it - keys.begin());
}
bool visible_name(const string &name) {
    if (name.empty() || name.size() > 256 || !g_utf8_validate(name.data(), name.size(), nullptr))
        return false;
    for (auto p = name.c_str(); *p; p = g_utf8_next_char(p)) {
        auto c = g_utf8_get_char(p);
        if (!g_unichar_isprint(c) || g_unichar_type(c) == G_UNICODE_FORMAT || c == 0x2028 || c == 0x2029)
            return false;
    }
    return true;
}
struct Profile {
    int mode, maximum;
    uint64_t test_limit;
    bool configured;
    string summary;
    array<string, 3> models;
    bool operator==(const Profile &) const = default;
};

optional<Profile> parse(JsonObject *view) {
    int mode = index_of(modes, field(view, "mode")), maximum = index_of(modes, field(view, "maximum_mode"));
    auto limit = number(view, "connection_test_limit_micro_usd"),
         today = number(view, "remaining_today_micro_usd"), month = number(view, "remaining_month_micro_usd"),
         unknown = number(view, "unknown_billing");
    if (mode < 0 || maximum < mode || !limit || !today || !unknown || *unknown > G_MAXUINT32 ||
        (!month && !empty_field(view, "remaining_month_micro_usd")))
        return {};
    auto source = field(view, "credential_source");
    if (!empty_field(view, "credential_source") && source != "environment" && source != "file" &&
        source != "secret_service")
        return {};
    auto status = field(view, "credential_status");
    string summary;
    if (status == "unchecked")
        summary = source.empty() ? "No provider configured" : "Credential unchecked";
    else if (status == "available")
        summary = "Credential available";
    else if (status == "missing")
        summary = "Credential missing";
    else if (status == "unsafe")
        summary = "Check credential file permissions";
    else if (status == "unavailable")
        summary = "Credential unavailable";
    else
        return {};
    if (maximum > 0) {
        summary += "\nRemaining budget    " + usd(*today) + " today";
        if (month)
            summary += "    ·    " + usd(*month) + " this month";
        if (*unknown)
            summary += "\nUsage pending for " + to_string(*unknown) + " request(s)";
    }
    Profile profile{mode, maximum, *limit, !source.empty(), summary, {}};
    auto *n = json_object_get_member(view, "models");
    if (!n || !JSON_NODE_HOLDS_ARRAY(n))
        return {};
    auto *models = json_node_get_array(n);
    if (json_array_get_length(models) > roles.size())
        return {};
    for (guint i = 0; i < json_array_get_length(models); ++i) {
        auto *entry = json_array_get_element(models, i);
        if (!JSON_NODE_HOLDS_OBJECT(entry))
            return {};
        auto *m = json_node_get_object(entry);
        auto role = index_of(roles, field(m, "role"));
        auto id = field(m, "model");
        auto input = number(m, "input_micro_usd_per_mtok"), output = number(m, "output_micro_usd_per_mtok"),
             max = number(m, "max_output_tokens");
        if (role < 0 || !profile.models[role].empty() || !visible_name(id) ||
            !visible_name(field(m, "price_version")) || !input || !output || !max || *max > G_MAXUINT32)
            return {};
        profile.models[role] = id + "\n" + usd(*input) + " input  ·  " + usd(*output) +
                               " output per million tokens\n" + to_string(*max) +
                               " output tokens per response";
    }
    return profile;
}

JsonObject *body(const char *type) {
    auto *o = json_object_new();
    json_object_set_string_member(o, "type", type);
    return o;
}

GtkWidget *paragraph(GtkWidget *box, const string &text = {}, const char *style = nullptr) {
    auto *w = add(box, label(text, style));
    gtk_label_set_wrap(GTK_LABEL(w), true);
    gtk_label_set_wrap_mode(GTK_LABEL(w), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_ellipsize(GTK_LABEL(w), PANGO_ELLIPSIZE_NONE);
    gtk_label_set_max_width_chars(GTK_LABEL(w), 58);
    return w;
}
void set(GtkWidget *w, const string &text) {
    gtk_label_set_text(GTK_LABEL(w), text.c_str());
}

enum class Choice { None, Pause, Demand, Limited, LocalCheck, LiveCheck };
struct Controls {
    shared_ptr<EvaChannel> channel;
    GtkWidget *title{}, *summary{}, *chooser{}, *price{}, *local{}, *live{}, *status{}, *pause{}, *demand{},
        *limited{};
    GtkWidget *review{}, *question{}, *approve{}, *cancel{};
    optional<Profile> profile;
    vector<int> available;
    gulong changed{};
    Choice choice = Choice::None;
    int selected = -1, pending_mode = -1, probe = -1;
    bool probing_live = false, checking = false;

    explicit Controls(shared_ptr<EvaChannel> channel) : channel(std::move(channel)) {}
    bool can(Choice action) const {
        if (!channel->active())
            return false;
        if (action == Choice::Pause)
            return pending_mode != 0 && (!profile || profile->mode != 0 || pending_mode > 0);
        if (!profile || !profile->configured || pending_mode != -1 || probe != -1)
            return false;
        if (action == Choice::Demand)
            return profile->maximum >= 1 && profile->mode != 1;
        if (action == Choice::Limited)
            return profile->maximum >= 2 && profile->mode != 2;
        return selected >= 0 &&
               (action == Choice::LocalCheck || (action == Choice::LiveCheck && profile->mode > 0 &&
                                                 profile->test_limit > 0 && profile->test_limit <= 10000));
    }
    void update() {
        gtk_widget_set_sensitive(pause, can(Choice::Pause));
        gtk_widget_set_sensitive(demand, can(Choice::Demand));
        gtk_widget_set_sensitive(limited, can(Choice::Limited));
        gtk_widget_set_sensitive(local, can(Choice::LocalCheck));
        gtk_widget_set_sensitive(live, can(Choice::LiveCheck));
        gtk_widget_set_sensitive(chooser, profile && selected >= 0 && probe == -1);
        set(price, profile && selected >= 0 ? profile->models[selected] : "No models available");
    }
    void dismiss() {
        visible(review, false);
        choice = Choice::None;
    }
    void ask(Choice action) {
        if (!can(action))
            return;
        choice = action;
        string message, caption;
        switch (action) {
        case Choice::Pause:
            message = "Pause cloud for all windows using this Eva profile? Eva saves local mode and "
                      "requests cancellation. A request may already have reached the provider.";
            caption = "Confirm pause";
            break;
        case Choice::Demand:
            message = "Allow cloud responses to explicit requests in all windows using this Eva profile? "
                      "This saves the change. Requests may incur charges.";
            caption = "Enable on demand";
            break;
        case Choice::Limited:
            message = "Allow paid cloud requests for background suggestions and explicit questions in all "
                      "windows using this Eva profile? This saves the change.";
            caption = "Allow suggestions";
            break;
        case Choice::LocalCheck:
            message = "Ask Eva to check local credential availability for " + string(names[selected]) +
                      "? The coordinator will not contact the model.";
            caption = "Check locally";
            break;
        case Choice::LiveCheck:
            message = "Send “Confirm readiness.” to the selected " + string(names[selected]) +
                      " model once? This may incur a charge. Eva’s local test limit is " +
                      usd(profile->test_limit) + ". No terminal text or files are attached.";
            caption = "Send test";
            break;
        default:
            return;
        }
        set(question, message);
        gtk_button_set_label(GTK_BUTTON(approve), caption.c_str());
        visible(review, true);
        gtk_widget_grab_focus(cancel);
    }
    void confirm() {
        auto action = choice;
        dismiss();
        if (action == Choice::None || !can(action))
            return;
        bool test = action == Choice::LocalCheck || action == Choice::LiveCheck;
        auto *o = body(test ? "provider_check" : "provider_set_mode");
        if (test) {
            probe = selected;
            checking = false;
            probing_live = action == Choice::LiveCheck;
            json_object_set_string_member(o, "role", roles[probe].data());
            json_object_set_boolean_member(o, "live", probing_live);
            set(status, "Waiting for the check result…");
        } else {
            pending_mode = action == Choice::Pause ? 0 : action == Choice::Demand ? 1 : 2;
            json_object_set_string_member(o, "mode", modes[pending_mode].data());
            set(status, "Waiting for Eva to confirm the mode…");
        }
        if (!channel->send(o)) {
            pending_mode = probe = -1;
            set(status, "Eva is unavailable.");
        }
        update();
    }
    void inspect() {
        if (!channel->send(body("provider_inspect")))
            set(status, "Provider settings are unavailable.");
    }
    void state(JsonObject *view) {
        auto next = view ? parse(view) : optional<Profile>{};
        if (next != profile && choice != Choice::Pause)
            dismiss();
        profile = std::move(next);
        if (!profile) {
            selected = probe = -1;
            available.clear();
            g_signal_handler_block(chooser, changed);
            gtk_drop_down_set_model(GTK_DROP_DOWN(chooser), nullptr);
            g_signal_handler_unblock(chooser, changed);
            set(title, "Provider state unavailable");
            set(summary, "Check the coordinator and refresh.");
            update();
            return;
        }
        if (pending_mode == profile->mode) {
            pending_mode = -1;
            set(status, "Eva confirmed the mode.");
        }
        if (!can(Choice::Pause) && choice == Choice::Pause)
            dismiss();
        set(title, string(titles[profile->mode]));
        set(summary, profile->summary);
        available.clear();
        g_autoptr(GtkStringList) list = gtk_string_list_new(nullptr);
        guint index = 0;
        for (int i = 0; i < 3; ++i) {
            if (profile->models[i].empty())
                continue;
            if (i == selected || (selected < 0 && i == 1))
                index = available.size();
            available.push_back(i);
            gtk_string_list_append(list, names[i].data());
        }
        g_signal_handler_block(chooser, changed);
        gtk_drop_down_set_model(GTK_DROP_DOWN(chooser), G_LIST_MODEL(list));
        gtk_drop_down_set_selected(GTK_DROP_DOWN(chooser), index);
        g_signal_handler_unblock(chooser, changed);
        selected = available.empty() ? -1 : available[index];
        if (probe >= 0 &&
            (probe != selected || !profile->configured || (probing_live && profile->mode == 0))) {
            probe = -1;
            set(status, "The mode or model changed. Check results are unavailable.");
        }
        update();
    }
    void result(JsonObject *view) {
        // v1 has no test ID. Accept one in-flight role and require its
        // checking phase before reporting a successful result.
        if (probe < 0 || selected != probe || field(view, "role") != roles[probe])
            return;
        auto *usage = json_object_get_member(view, "usage_reported");
        auto cost = number(view, "estimated_micro_usd");
        if (!usage || json_node_get_value_type(usage) != G_TYPE_BOOLEAN ||
            (!cost && !empty_field(view, "estimated_micro_usd")))
            return;
        auto phase = field(view, "phase"), outcome = field(view, "status");
        if (phase == "checking" && outcome == "checking") {
            checking = true;
            return;
        }
        if (phase != "finished")
            return;
        string message = "Eva could not complete the check.";
        if (checking && outcome == "connected" && probing_live)
            message = "Connection verified.";
        else if (checking && outcome == "credential_available" && !probing_live)
            message = "Credential available locally.";
        else if (outcome == "provider_Busy")
            message = "Eva is busy. Try again later.";
        else if (outcome == "provider_Cancelled")
            message = "Check cancelled.";
        else if (outcome == "provider_Budget")
            message = "The check exceeds the available budget.";
        if (cost && probing_live)
            message += (json_node_get_boolean(usage) ? "  Estimated cost " : "  Usage unknown. Reserved ") +
                       usd(*cost);
        probe = -1;
        set(status, message);
        update();
    }
    void receive(JsonObject *msg) {
        auto type = field(msg, "type");
        if (type == "operation_error") {
            auto op = field(msg, "operation");
            if (op != "provider_mode" && op != "provider_controls" && op != "privacy")
                return;
            dismiss();
            pending_mode = probe = -1;
            state(nullptr);
            if (op == "provider_mode" && field(msg, "reason") == "mode_not_saved")
                set(status, "Eva reverted to local mode for this session. Saving failed. Check the mode "
                            "after restarting Eva.");
            else
                set(status, op == "privacy" ? "Unlock the desktop and refresh."
                                            : "Eva could not apply this request.");
        } else if (type == "provider_state" || type == "provider_check_result") {
            auto *node = json_object_get_member(msg, "view");
            auto *view = node && JSON_NODE_HOLDS_OBJECT(node) ? json_node_get_object(node) : nullptr;
            if (type == "provider_state")
                state(view);
            else if (view)
                result(view);
        }
    }
};

void present(GtkWindow *parent, shared_ptr<EvaChannel> channel, bool ask_pause) {
    if (!parent || !channel || !channel->active())
        return;
    auto *windows = gtk_window_get_toplevels();
    for (guint i = 0; i < g_list_model_get_n_items(windows); ++i) {
        g_autoptr(GtkWindow) window = GTK_WINDOW(g_list_model_get_item(windows, i));
        auto *controls = static_cast<Controls *>(g_object_get_data(G_OBJECT(window), key));
        if (controls && gtk_window_get_transient_for(window) == parent) {
            gtk_window_present(window);
            if (ask_pause)
                controls->ask(Choice::Pause);
            return;
        }
    }
    auto v = make_shared<Controls>(channel);
    auto *body = pad(column(12), 18);
    auto *d = dialog(parent, "Eva cloud settings", 590, 600, body);
    g_object_set_data(G_OBJECT(d), key, v.get());
    auto *settings = column(12);
    add(body, scroll(settings));
    auto *header = add(settings, row());
    v->title = expand(add(header, label("Loading settings…", "title")));
    add(header, button("Refresh", [v] { v->inspect(); }));
    v->summary = paragraph(settings);
    paragraph(settings, "The mode applies to every window using this Eva profile and persists after restart.",
              "muted");
    auto *modes_row = add(settings, row());
    v->pause = add(modes_row, button("Pause cloud", [v] { v->ask(Choice::Pause); }));
    v->demand = add(modes_row, button("Cloud on demand", [v] { v->ask(Choice::Demand); }));
    v->limited = add(modes_row, button("Limited suggestions", [v] { v->ask(Choice::Limited); }));
    add(settings, gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    auto *models = add(settings, row());
    add(models, label("Model role", "title"));
    v->chooser = add(models, expand(gtk_drop_down_new(nullptr, nullptr)));
    v->price = paragraph(settings);
    auto *checks = add(settings, row());
    v->local = add(checks, button("Local status", [v] { v->ask(Choice::LocalCheck); }));
    v->live = add(checks, button("Test connection", [v] { v->ask(Choice::LiveCheck); }));
    paragraph(settings,
              "Local status checks availability on this device. Testing a connection sends a fixed message "
              "and may incur a charge.",
              "muted");
    v->status = paragraph(body);
    v->review = add(body, column(10));
    add(v->review, gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    v->question = paragraph(v->review);
    auto *buttons = add(v->review, row());
    gtk_widget_set_halign(buttons, GTK_ALIGN_END);
    v->cancel = add(buttons, button("Cancel", [v] { v->dismiss(); }));
    v->approve = add(buttons, button("Confirm", [v] { v->confirm(); }));
    v->changed = g_signal_connect(v->chooser, "notify::selected",
                                  G_CALLBACK(+[](GtkDropDown *chooser, GParamSpec *, Controls *c) {
                                      auto i = gtk_drop_down_get_selected(chooser);
                                      c->selected = i < c->available.size() ? c->available[i] : -1;
                                      c->dismiss();
                                      c->update();
                                  }),
                                  v.get());
    v->dismiss();
    v->update();
    channel->listen(d, [v](JsonObject *o) { v->receive(o); });
    gtk_window_present(d);
    v->inspect();
    if (ask_pause)
        v->ask(Choice::Pause);
}
} // namespace
void eva_provider(GtkWindow *parent, shared_ptr<EvaChannel> channel) {
    present(parent, std::move(channel), false);
}
void eva_pause_cloud(GtkWindow *parent, shared_ptr<EvaChannel> channel) {
    present(parent, std::move(channel), true);
}
} // namespace temper
