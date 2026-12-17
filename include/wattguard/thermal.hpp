#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace wattguard {

inline constexpr std::string_view kDefaultHwmonRoot = "/sys/class/hwmon";
inline constexpr std::string_view kDefaultThermalRoot = "/sys/class/thermal";

enum class ThermalSource {
  Hwmon,
  ThermalZone,
};

[[nodiscard]] std::string_view to_string(ThermalSource source) noexcept;

struct ThermalSensor {
  ThermalSource source = ThermalSource::Hwmon;
  std::string device;
  std::optional<std::string> label;
  std::string channel;
  double temperature_c = 0.0;
};

struct ThermalSnapshot {
  std::vector<ThermalSensor> sensors;
};

[[nodiscard]] double millidegrees_to_celsius(std::int64_t millidegrees) noexcept;

[[nodiscard]] ThermalSnapshot
read_thermal_snapshot(const std::filesystem::path &hwmon_root = kDefaultHwmonRoot,
                      const std::filesystem::path &thermal_root = kDefaultThermalRoot);

} // namespace wattguard
