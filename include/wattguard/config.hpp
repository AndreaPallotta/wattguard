#pragma once

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "wattguard/kmod_client.hpp"

namespace wattguard {

enum class PowerStateMatch { Any, Ac, Battery };

struct CgroupOverride {
  std::string slice;
  std::optional<int> cpu_weight;
  std::optional<int> io_weight;
  std::optional<std::string> cpu_max;
  std::optional<std::string> memory_high;
  [[nodiscard]] bool empty() const noexcept {
    return slice.empty() && !cpu_weight.has_value() && !io_weight.has_value() &&
           !cpu_max.has_value() && !memory_high.has_value();
  }
};

struct PolicyRule {
  std::string name;
  int priority = 0;
  PowerStateMatch power_state = PowerStateMatch::Any;
  std::optional<double> min_temp_c;
  std::optional<double> max_temp_c;
  std::optional<double> min_psi_cpu_avg10;
  std::optional<double> min_psi_mem_avg10;
  std::optional<double> min_psi_io_avg10;
  std::vector<WorkloadClass> workloads;
  std::optional<std::string> power_profile;
  CgroupOverride cgroup;
};

struct PolicyConfig {
  std::string default_power_profile = "balanced";
  std::chrono::seconds cooldown{30};
  double temp_hysteresis_c = 5.0;
  double psi_hysteresis_pct = 5.0;
  std::vector<PolicyRule> rules;
};

struct ConfigParseResult {
  std::optional<PolicyConfig> config;
  std::vector<std::string> errors;
};

[[nodiscard]] ConfigParseResult parse_config_toml(std::string_view content);
[[nodiscard]] ConfigParseResult load_config_file(const std::filesystem::path &path);
[[nodiscard]] std::optional<std::filesystem::path> find_default_config_path();

} // namespace wattguard
