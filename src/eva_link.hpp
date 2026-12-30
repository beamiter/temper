#pragma once
#include <cstdint>
#include <functional>
#include <json-glib/json-glib.h>
#include <memory>
#include <string>
#include <vector>

namespace temper {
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
