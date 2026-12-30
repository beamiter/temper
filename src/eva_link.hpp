#pragma once
#include <algorithm>
#include <cstdint>
#include <functional>
#include <json-glib/json-glib.h>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace temper {
namespace eva_protocol {
inline bool identifier(std::string_view name) {
    return !name.empty() && name.size() <= 128 && std::ranges::all_of(name, [](unsigned char c) {
        return g_ascii_isalnum(c) || c == '-' || c == '_' || c == '.' || c == ':';
    });
}

// Only the pane knows its active revision. The transport can independently
// reject malformed contexts, foreign hosts and actions outside a project.
inline bool project_context(JsonNode *node, std::string_view host) {
    if (!node || !JSON_NODE_HOLDS_OBJECT(node))
        return false;
    auto *context = json_node_get_object(node);
    auto field = [context](const char *key) -> std::string_view {
        auto *v = json_object_get_member(context, key);
        return v && json_node_get_value_type(v) == G_TYPE_STRING ? json_node_get_string(v) : "";
    };
    auto *revision = json_object_get_member(context, "revision");
    auto *task = json_object_get_member(context, "task_id");
    return json_object_get_size(context) == 5 && identifier(host) && field("host_id") == host &&
           identifier(field("pane_id")) && identifier(field("project_id")) && task &&
           (JSON_NODE_HOLDS_NULL(task) || identifier(field("task_id"))) && revision &&
           json_node_get_value_type(revision) == G_TYPE_INT64 && json_node_get_int(revision) > 0;
}

// Both transport and pane channels enforce the negotiated request/reply boundary.
inline bool allowed(JsonObject *message, std::string_view host, bool reports, bool actions, bool outgoing) {
    auto *v = json_object_get_member(message, "type");
    if (!v || json_node_get_value_type(v) != G_TYPE_STRING)
        return true;
    std::string_view type = json_node_get_string(v);
    if (!type.starts_with("plan_") && !type.starts_with("retained_plan_report_"))
        return true;

    // The v1 plan_result is unscoped. Only a pending session may interpret it.
    if (type == "plan_catalog")
        return true;
    if (type == "plan_create" || type == "plan_review" || type == "plan_proof_read" ||
        type == "plan_retire" || type == "plan_transfer_export" || type == "plan_transfer_claim" ||
        type == "plan_recovery_export" || type == "plan_recovery_cancel" || type == "plan_recovery_claim")
        return outgoing;
    if (type == "plan_result" || type == "plan_view" || type == "plan_catalog_result" ||
        type == "plan_transfer_offer" || type == "plan_transfer_result" ||
        type == "plan_control_transferred" || type == "plan_recovery_offer" || type == "plan_recovery_result")
        return !outgoing;
    auto *context = json_object_get_member(message, "context");
    if (type == "plan_proof_page")
        return !outgoing && (!json_object_has_member(message, "prepared_goal_checks") ||
                             (actions && project_context(context, host)));

    // Every workspace negotiates proposals and delegation. Reviewed binding
    // uses these base capabilities, including approval of a selected proposal.
    if (type == "plan_select_reviewed" || type == "plan_approve_selected")
        return outgoing && project_context(context, host);
    if (type == "plan_selection_result" || type == "plan_approval_result")
        return !outgoing && project_context(context, host);

    // Never substitute the unreviewed repair or generic selection routes.
    if (type == "plan_prepare_node" || type == "plan_repair_proof_read" ||
        type == "plan_repair_propose_reviewed")
        return outgoing && actions && project_context(context, host);
    if (type == "plan_node_preparation_result" || type == "plan_repair_proof_page")
        return !outgoing && actions && project_context(context, host);

    if (!reports || !context || !JSON_NODE_HOLDS_OBJECT(context))
        return false;
    // Procedure reviews require a different, unadvertised feature. Unknown
    // extensions and frames in the wrong direction must not ride this grant.
    constexpr std::string_view requests[]{"plan_report_catalog",
                                          "plan_report_read",
                                          "plan_report_seal",
                                          "plan_report_retention_preview",
                                          "plan_retire_retaining_report",
                                          "plan_report_release_preview",
                                          "plan_report_release",
                                          "plan_report_recovery_export",
                                          "plan_report_recovery_cancel",
                                          "plan_report_recovery_claim"};
    constexpr std::string_view replies[]{"plan_report_catalog_page",     "plan_report_page",
                                         "plan_report_result",           "plan_report_change_result",
                                         "plan_report_retention_review", "plan_report_release_review",
                                         "plan_report_release_result",   "retained_plan_report_released",
                                         "plan_report_recovery_offer",   "plan_report_recovery_result"};
    return outgoing ? std::ranges::find(requests, type) != std::end(requests)
                    : std::ranges::find(replies, type) != std::end(replies);
}
} // namespace eva_protocol

struct EvaRect {
    double x{}, y{}, width{}, height{};
    bool operator==(const EvaRect &) const = default;
};

// Protocol 1 host, one per native window. Tick on the UI thread.
// Drawing is authorized by an exact grant, never by a coordinator snapshot.
class EvaLink {
  public:
    EvaLink();
    EvaLink(std::string socket_path, std::string session);
    ~EvaLink();
    // Enable before the first tick. Messages are borrowed during calls.
    void enable_workspace(std::function<void(JsonObject *)> receiver);
    bool workspace_ready() const;
    bool extended_workspace() const;
    bool reports_supported() const;
    bool plan_actions_supported() const;
    uint64_t connection_serial() const;
    const std::string &host_id() const;
    bool send_workspace(JsonObject *body);
    void tick();
    bool ready() const;
    bool authorized() const;
    bool blocked() const;
    bool retiring() const;
    std::string status() const;
    std::string mode() const;
    std::string pose() const;
    std::string skin() const;
    std::string motion() const;

    // Opaque per-connection keys reject callbacks captured before reconnect.
    // Only pass these back after native presentation of the matching frame.
    std::string key() const;
    std::string pending_key() const;
    void presented(const std::string &key);
    void retired(const std::string &key, std::uint64_t serial);

    void geometry(EvaRect viewport, std::vector<EvaRect> candidates, std::vector<EvaRect> exclusions);
    void focus(bool focused);
    void input(bool active, bool selecting);
    void presence(const std::string &mode);
    void recall();
    void appearance(const std::string &skin, const std::string &motion);
    void withdraw();
    bool cleared_to_close() const;

  private:
    struct State;
    std::unique_ptr<State> state;
};
} // namespace temper
