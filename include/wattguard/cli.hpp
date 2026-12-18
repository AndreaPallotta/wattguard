#pragma once

#include <chrono>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "wattguard/power.hpp"
#include "wattguard/psi.hpp"
#include "wattguard/thermal.hpp"

namespace wattguard {

inline constexpr std::chrono::milliseconds kDefaultWatchInterval{1000};
inline constexpr std::chrono::milliseconds kMinWatchInterval{100};
inline constexpr std::chrono::milliseconds kMaxWatchInterval{3600000};

struct SystemTelemetry {
  PowerSnapshot power;
  ThermalSnapshot thermal;
  PsiSnapshot psi;
};

enum class CliCommand {
  Help,
  Version,
  Status,
  Watch,
  Explain,
  Reload,
};

struct CliOptions {
  CliCommand command = CliCommand::Help;
  bool json = false;
  bool dry_run = false;
  std::chrono::milliseconds interval = kDefaultWatchInterval;
  std::optional<std::filesystem::path> config_path;
  std::optional<std::filesystem::path> socket_path;
};

struct CliParseResult {
  std::optional<CliOptions> options;
  std::string error;
};

[[nodiscard]] std::optional<std::chrono::milliseconds>
parse_interval_ms(std::string_view text) noexcept;

[[nodiscard]] CliParseResult parse_cli_args(std::span<const std::string_view> args);

[[nodiscard]] SystemTelemetry
read_system_telemetry(const std::filesystem::path &power_root = kDefaultPowerSupplyRoot,
                      const std::filesystem::path &hwmon_root = kDefaultHwmonRoot,
                      const std::filesystem::path &thermal_root = kDefaultThermalRoot,
                      const std::filesystem::path &psi_root = kDefaultPsiRoot);

[[nodiscard]] std::string escape_json_string(std::string_view input);
[[nodiscard]] std::string format_telemetry_text(const SystemTelemetry &telemetry);
[[nodiscard]] std::string format_telemetry_json(const SystemTelemetry &telemetry);
[[nodiscard]] std::string format_help(std::string_view program_name = "wattguard");

} // namespace wattguard
