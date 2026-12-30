#pragma once
#include <cstdint>
#include <gtk/gtk.h>
#include <optional>
#include <string>
#include <vector>

namespace temper {
struct ViewerSource {
    uint32_t id;
    std::string label;
    bool operator==(const ViewerSource &) const = default;
};
struct ViewerUpdate {
    std::string state, detail, session, epoch, clipboard, input;
    bool can_release = false, can_request = false;
    uint32_t current = 0;
    std::vector<ViewerSource> sources;
};
std::optional<ViewerUpdate> parse_viewer_event(const std::string &line);
void remote_desktop(GtkWindow *parent);
} // namespace temper
