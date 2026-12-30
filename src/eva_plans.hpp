#pragma once
#include "eva_channel.hpp"
#include "eva_inbox.hpp"
#include "eva_plan_proofs.hpp"
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace temper {
void eva_plans(GtkWindow *parent, std::shared_ptr<EvaChannel> channel);

namespace plans {
struct Task {
    std::string id, role, description;
    std::vector<std::string> dependencies;
    bool operator==(const Task &) const = default;
};
using Graph = std::vector<Task>;
std::string encode(const Graph &tasks);
Graph decode(const std::string &json);

// One request at a time. A complete, scoped review is required for export.
// Draft approval is scoped to one prepared selection. Commands are entered and
// approved separately in the task composer.
class Session {
  public:
    // Only a live pane can bind suggestions from its own inbox.
    explicit Session(std::shared_ptr<EvaChannel> channel);
    Session(EvaContext context, std::function<bool(JsonObject *)> send, bool recovery_supported = false,
            bool reports_supported = false, bool plan_actions_supported = false);
    void refresh();
    void create(const Graph &graph);
    void review(const std::string &plan);
    // Retiring without a retained report and retiring with one are separate
    // coordinator operations. Neither may silently substitute for the other.
    bool can_retire() const;
    bool can_seal() const;
    void seal();
    void preview_retention();
    void retire();
    void retire_retaining(const std::string &approval);
    const std::string &retention_digest() const { return retention; }
    const std::string &report_digest() const { return report; }
    const std::string &retirement_digest() const { return retirement; }
    const std::string &evidence_digest() const { return digest; }
    struct Draft {
        std::string node, selection, proposal, title, goal;
        EvaSuggestionPtr suggestion = {};
    };
    std::vector<std::string> ready_nodes() const;
    const std::vector<Failure> &repairs() const { return proofs.failures; }
    const Draft &draft() const { return prepared; }
    std::string task_summary(const std::string &node) const;
    void bind_suggestion(const std::string &node, const EvaSuggestionPtr &item);
    void prepare(const std::string &node);
    void approve(const std::string &selection);
    void forget_draft();
    void propose_repair(const std::string &node, const std::string &repair_digest);
    void offer(const std::string &address);
    void claim(const std::string &code);
    void export_recovery();
    void cancel_recovery();
    void claim_recovery(const std::string &code);
    bool observe(JsonObject *reply);
    bool tick();
    std::string address() const;
    struct Entry {
        std::string id, label;
        size_t count;
    };
    const std::vector<Entry> &catalog() const { return entries; }
    const std::string &status() const { return message; }
    const std::string &detail() const { return text; }
    const std::string &reviewed() const { return selected; }
    const std::string &code() const { return transfer; }
    const std::string &recovery_code() const { return ticket; }
    bool recovery_supported() const { return recovery_enabled; }
    bool busy() const { return !pending.empty(); }
    bool loaded() const { return ready; }
    uint64_t version() const { return generation; }

  private:
    struct Node {
        std::string id, state, operation;
        std::string prerequisite = {};
    };
    EvaContext context;
    std::function<bool(JsonObject *)> send;
    std::vector<Entry> entries;
    std::vector<Node> nodes;
    std::string message, pending, selected, target, digest, text, receiver, transfer, expected_code;
    std::string ticket, request_id, recovered;
    std::string retirement, report, retention, retired;
    std::shared_ptr<EvaChannel> inbox;
    EvaSuggestionPtr binding;
    bool suggestion_current() const;
    bool kept = false;
    bool recovery_enabled, reports_enabled, actions_enabled;
    Graph reviewed_graph;
    ProofReview proofs;
    Draft prepared;
    std::string action_node, expected_selection, expected_proposal;
    int64_t draft_until = 0;
    bool action_reply(JsonObject *reply, const std::string &type, const std::string &status);
    void check_draft(const Draft &draft) const;
    size_t offset = 0;
    bool ready = false;
    int64_t deadline = 0, expires = 0;
    uint64_t generation = 0;
    void discard();
    void request(const char *type, JsonObject *body = nullptr);
    void recovery_request(const char *type, const std::string &code = {});
    bool recovery_reply(JsonObject *reply, const std::string &type);
    void fail(const std::string &reason);
    void change(const char *type, const char *field, const std::string &value);
    bool change_reply(JsonObject *reply, const std::string &type, const std::string &status);
    void proof();
    void view(JsonObject *reply);
    void page(JsonObject *reply);
};
} // namespace plans
} // namespace temper
