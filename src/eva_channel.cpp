#include "eva_channel.hpp"
#include "eva_link.hpp"
#include <algorithm>
#include <utility>

namespace temper {
namespace {
bool equal_string(JsonObject *object, const char *key, const std::string &wanted) {
    auto *v = json_object_get_member(object, key);
    return v && json_node_get_value_type(v) == G_TYPE_STRING && wanted == json_node_get_string(v);
}
bool explicit_null(JsonObject *object, const char *key) {
    auto *v = json_object_get_member(object, key);
    return v && JSON_NODE_HOLDS_NULL(v);
}
constexpr auto listener_key = "temper-eva-listener";
} // namespace

JsonObject *EvaContext::encode() const {
    auto *o = json_object_new();
    json_object_set_string_member(o, "host_id", host_id.c_str());
    json_object_set_string_member(o, "pane_id", pane_id.c_str());
    if (task_id.empty())
        json_object_set_null_member(o, "task_id");
    else
        json_object_set_string_member(o, "task_id", task_id.c_str());
    if (project_id.empty())
        json_object_set_null_member(o, "project_id");
    else
        json_object_set_string_member(o, "project_id", project_id.c_str());
    json_object_set_int_member(o, "revision", revision);
    return o;
}

bool EvaContext::matches(JsonObject *message) const {
    auto *node = message ? json_object_get_member(message, "context") : nullptr;
    if (!node || !JSON_NODE_HOLDS_OBJECT(node))
        return false;
    auto *o = json_node_get_object(node);
    auto *r = json_object_get_member(o, "revision");
    return json_object_get_size(o) == 5 && equal_string(o, "host_id", host_id) &&
           equal_string(o, "pane_id", pane_id) &&
           (task_id.empty() ? explicit_null(o, "task_id") : equal_string(o, "task_id", task_id)) &&
           (project_id.empty() ? explicit_null(o, "project_id")
                               : equal_string(o, "project_id", project_id)) &&
           r && json_node_get_value_type(r) == G_TYPE_INT64 && json_node_get_int(r) > 0 &&
           uint64_t(json_node_get_int(r)) == revision;
}

// Windows own their listeners. A callback may close a window (including its
// own) or open another one while replies are being delivered.
struct EvaChannel::Slot {
    GtkWindow *window;
    std::function<void(JsonObject *)> callback;
};

EvaChannel::EvaChannel(EvaContext context, std::function<bool(JsonObject *)> transmit, bool extended,
                       bool reports, bool plan_actions)
    : context_(std::move(context)), extended_(extended), reports_(extended && reports),
      plan_actions_(reports_ && plan_actions), transmit_(std::move(transmit)) {
}
EvaChannel::~EvaChannel() {
    invalidate();
}

bool EvaChannel::send(JsonObject *body) {
    g_autoptr(JsonObject) owned = body;
    if (!active() || !owned ||
        !eva_protocol::allowed(body, context_.host_id, reports(), plan_actions(), true) ||
        (json_object_has_member(body, "context") && !context_.matches(body)))
        return false;
    auto transmit = transmit_;
    return transmit(body);
}

void EvaChannel::listen(GtkWindow *dialog, std::function<void(JsonObject *)> on_message) {
    if (!active()) {
        gtk_window_destroy(dialog);
        return;
    }
    std::erase_if(listeners_, [](const auto &slot) { return slot.expired(); });
    auto slot = std::make_shared<Slot>(Slot{dialog, std::move(on_message)});
    listeners_.push_back(slot);
    g_object_set_data_full(G_OBJECT(dialog), listener_key, new std::shared_ptr<Slot>(std::move(slot)),
                           [](void *p) {
                               auto *holder = static_cast<std::shared_ptr<Slot> *>(p);
                               (*holder)->window = nullptr;
                               delete holder;
                           });
    g_signal_connect(dialog, "unrealize", G_CALLBACK(+[](GtkWidget *w, gpointer) {
                         g_object_set_data(G_OBJECT(w), listener_key, nullptr);
                     }),
                     nullptr);
}

void EvaChannel::drain_report(std::function<bool(JsonObject *)> consume) {
    if (reports() && !report_draining())
        report_drain_ = std::move(consume);
}

void EvaChannel::receive(JsonObject *message) {
    if (!message || !active() ||
        !eva_protocol::allowed(message, context_.host_id, reports(), plan_actions(), false) ||
        (json_object_has_member(message, "context") && !context_.matches(message)))
        return;
    // A desktop withdrawal also revokes pending reviews and local snapshots.
    // Retire all work dialogs together, including any transient confirmations.
    // The host binds a fresh revision before accepting further requests.
    if (equal_string(message, "type", "dialogue_history_withdrawn")) {
        invalidate();
        return;
    }
    // Never swallow asynchronous retained_plan_report_released revocations.
    if (report_draining()) {
        auto *type = json_object_get_member(message, "type");
        if (type && json_node_get_value_type(type) == G_TYPE_STRING &&
            g_str_has_prefix(json_node_get_string(type), "plan_report_")) {
            auto consume = report_drain_;
            if (consume(message)) {
                report_drain_ = {};
                return;
            }
        }
    }
    auto listeners = listeners_;
    for (auto &weak : listeners)
        if (auto slot = weak.lock(); active() && slot && slot->window && slot->callback)
            slot->callback(message);
}

void EvaChannel::invalidate() {
    transmit_ = {};
    report_drain_ = {};
    auto listeners = std::exchange(listeners_, {});
    for (auto &weak : listeners)
        if (auto slot = weak.lock(); slot && slot->window)
            gtk_window_destroy(slot->window);
}
} // namespace temper
