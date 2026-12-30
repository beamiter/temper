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
// Both transport and pane channels enforce the negotiated request/reply boundary.
inline bool allowed(JsonObject *message, bool reports, bool outgoing) {
    auto *v = json_object_get_member(message, "type");
    if (!v || json_node_get_value_type(v) != G_TYPE_STRING)
        return true;
    std::string_view type = json_node_get_string(v);
    // Ordinary plan_retire is part of the existing delegation protocol.
    if (!type.starts_with("plan_report_") && !type.starts_with("retained_plan_report_") &&
        type != "plan_retire_retaining_report")
        return true;
    auto *context = json_object_get_member(message, "context");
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
