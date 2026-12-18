#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <vector>

#include "wattguard/cli.hpp"
#include "wattguard/config.hpp"

namespace wattguard {

struct PolicyState {
  std::optional<std::string> active_rule;
  std::chrono::steady_clock::time_point last_transition{};
  bool has_transitioned = false;
};

struct RuleTrace {
  std::string rule_name;
  int priority = 0;
  bool matched = false;
  std::string reason;
};

struct PolicyDecision {
  std::optional<std::string> matched_rule;
  std::string power_profile;
  CgroupOverride cgroup;
  bool held_by_cooldown = false;
  bool held_by_hysteresis = false;
  std::vector<RuleTrace> trace;
  PolicyState next_state;
};

[[nodiscard]] PolicyDecision evaluate_policy(const PolicyConfig &config,
                                             const SystemTelemetry &telemetry,
                                             const std::vector<WorkloadClass> &active_workloads,
                                             const PolicyState &prev_state,
                                             std::chrono::steady_clock::time_point now);

[[nodiscard]] std::string format_policy_explain_text(const PolicyDecision &decision);
[[nodiscard]] std::string format_policy_explain_json(const PolicyDecision &decision);

} // namespace wattguard
