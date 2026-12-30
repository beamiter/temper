#pragma once

#include <cstdint>
#include <json-glib/json-glib.h>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace temper::plans {
struct Failure {
    std::string node, digest;
    std::int64_t attempt, exit_code;
};

// One review, with both repair and prepared-goal evidence negotiated.
// Session validates the plan, context and base node proofs before each page.
class ProofReview {
  public:
    void accept(JsonObject *page);
    std::string snapshot;
    std::vector<Failure> failures;
    std::map<std::string, std::string> goals;

  private:
    std::int64_t next_offset = 0;
    std::set<std::string> failure_operations, goal_operations;
    void append(JsonObject *page);
};
} // namespace temper::plans
