#include "task_evidence.hpp"
#include "ui.hpp"
#include <limits>

namespace temper::task_evidence {
namespace {
using namespace std;
string stamp() {
    g_autoptr(GDateTime) now = g_date_time_new_now_utc();
    return ui::take(g_date_time_format_iso8601(now));
}
string status(TaskCheck check) {
    switch (check) {
    case TaskCheck::Passed:
        return "Passed";
    case TaskCheck::Failed:
        return "Failed";
    case TaskCheck::Inconclusive:
        return "Inconclusive";
    case TaskCheck::Cancelled:
        return "Cancelled";
    default:
        return "Unavailable";
    }
}
string source(const Origin &origin, const string &fingerprint) {
    return "Local task   " + origin.name + "\nRun   " + origin.run + "\nSnapshot   " +
           (fingerprint.empty() ? "unavailable" : fingerprint) + "\n";
}
// Distinguish an abbreviated excerpt from a whole patch. A large draft may
// still be edited locally, but Packet::encode blocks saving or transfer.
materials::Item excerpt(string kind, string label, string header, const string &data, bool partial) {
    if (data.empty())
        return {};
    constexpr size_t limit = 128 * 1024;
    size_t size = min(data.size(), limit);
    if (size < data.size()) {
        while (size && (static_cast<unsigned char>(data[size]) & 0xc0) == 0x80)
            --size;
        partial = true;
    }
    auto valid = ui::take(g_utf8_make_valid(data.data(), size));
    if (valid != string_view(data).substr(0, size))
        header += "Invalid or binary characters were replaced for display.\n";
    if (partial)
        header += "Partial capture. Some content is missing.\n";
    return {std::move(kind), std::move(label), std::move(header) + "\n" + valid, partial};
}
} // namespace

void Log::finish() {
    captured = stamp();
}

materials::Item validation(const Origin &origin, const Log &log, TaskCheck check,
                           const std::string &fingerprint) {
    if (!origin.attempt || log.captured.empty())
        return {};
    auto title = "Validation log · Check " + std::to_string(origin.attempt);
    auto header = source(origin, fingerprint) + "Captured   " + log.captured + "\n" + title + "   ·   " +
                  status(check) + "\n";
    return excerpt("Log", title, std::move(header), log.bytes, log.clipped);
}

materials::Item diff(const Origin &origin, const task_diff::Snapshot &snapshot) {
    auto header = source(origin, snapshot.fingerprint) + "Added   " + stamp() + "\nBase   " + snapshot.base +
                  "\nHEAD   " + snapshot.head + "\nIncludes existing working tree changes.\n";
    if (!snapshot.notice.empty())
        header += snapshot.notice + "\n";
    return excerpt("Diff", "Captured task diff", std::move(header), snapshot.patch,
                   !snapshot.complete || !snapshot.notice.empty());
}

bool append(materials::Packet &draft, materials::Item item) {
    if (item.text.empty() || draft.items.size() >= materials::max_items)
        return false;
    draft.items.push_back(std::move(item));
    if (draft.revision == std::numeric_limits<int64_t>::max()) {
        draft.revision = 1;
        draft.conversation = "temper-" + ui::take(g_uuid_string_random());
    } else
        ++draft.revision;
    return true;
}
} // namespace temper::task_evidence
