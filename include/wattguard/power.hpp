#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace wattguard {

inline constexpr std::string_view kDefaultPowerSupplyRoot = "/sys/class/power_supply";

enum class BatteryStatus {
  Charging,
  Discharging,
  Full,
  NotCharging,
  Unknown,
};

[[nodiscard]] std::string_view to_string(BatteryStatus status) noexcept;
[[nodiscard]] BatteryStatus parse_battery_status(std::string_view text) noexcept;

struct AcAdapterInfo {
  std::string name;
  std::optional<bool> online;
};

struct BatteryInfo {
  std::string name;
  BatteryStatus status = BatteryStatus::Unknown;
  std::optional<int> capacity_percent;
  std::optional<double> power_watts;
};

struct PowerSnapshot {
  std::optional<bool> ac_online;
  std::vector<AcAdapterInfo> ac_adapters;
  std::vector<BatteryInfo> batteries;
};

[[nodiscard]] PowerSnapshot
read_power_snapshot(const std::filesystem::path &sysfs_root = kDefaultPowerSupplyRoot);

} // namespace wattguard
