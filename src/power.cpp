#include "wattguard/power.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>

namespace wattguard {
namespace {

constexpr double kMicrowattsPerWatt = 1'000'000.0;
constexpr double kPicoWattsPerWatt = 1'000'000'000'000.0;

std::string_view trim_ascii(std::string_view text) noexcept {
  constexpr std::string_view kWhitespace = " \t\r\n";
  const auto first = text.find_first_not_of(kWhitespace);
  if (first == std::string_view::npos) {
    return {};
  }
  const auto last = text.find_last_not_of(kWhitespace);
  return text.substr(first, last - first + 1);
}

std::optional<std::string> read_trimmed_line(const std::filesystem::path &path) {
  std::ifstream file(path);
  if (!file.is_open()) {
    return std::nullopt;
  }

  std::string line;
  if (!std::getline(file, line)) {
    return std::nullopt;
  }

  const auto trimmed = trim_ascii(line);
  if (trimmed.empty()) {
    return std::nullopt;
  }
  return std::string(trimmed);
}

std::optional<std::int64_t> parse_int64(std::string_view text) noexcept {
  const auto trimmed = trim_ascii(text);
  if (trimmed.empty()) {
    return std::nullopt;
  }

  std::int64_t value = 0;
  const char *const begin = trimmed.data();
  const char *const end = begin + trimmed.size();
  const auto [ptr, ec] = std::from_chars(begin, end, value);
  if (ec != std::errc{} || ptr != end) {
    return std::nullopt;
  }
  return value;
}

std::optional<bool> parse_online(const std::filesystem::path &dir) {
  const auto raw = read_trimmed_line(dir / "online");
  if (!raw.has_value()) {
    return std::nullopt;
  }
  const auto value = parse_int64(*raw);
  if (!value.has_value()) {
    return std::nullopt;
  }
  if (*value == 1) {
    return true;
  }
  if (*value == 0) {
    return false;
  }
  return std::nullopt;
}

std::optional<int> parse_capacity(const std::filesystem::path &dir) {
  const auto raw = read_trimmed_line(dir / "capacity");
  if (!raw.has_value()) {
    return std::nullopt;
  }
  const auto value = parse_int64(*raw);
  if (!value.has_value() || *value < 0 || *value > 100) {
    return std::nullopt;
  }
  return static_cast<int>(*value);
}

std::optional<double> parse_power_watts(const std::filesystem::path &dir) {
  if (const auto raw_power = read_trimmed_line(dir / "power_now"); raw_power.has_value()) {
    if (const auto power_uw = parse_int64(*raw_power); power_uw.has_value() && *power_uw >= 0) {
      return static_cast<double>(*power_uw) / kMicrowattsPerWatt;
    }
  }

  const auto raw_current = read_trimmed_line(dir / "current_now");
  const auto raw_voltage = read_trimmed_line(dir / "voltage_now");
  if (!raw_current.has_value() || !raw_voltage.has_value()) {
    return std::nullopt;
  }

  const auto current_ua = parse_int64(*raw_current);
  const auto voltage_uv = parse_int64(*raw_voltage);
  if (!current_ua.has_value() || !voltage_uv.has_value() || *voltage_uv < 0) {
    return std::nullopt;
  }

  // Convert to double before fabs/multiplication to avoid INT64_MIN and int64_t overflow UB.
  const double abs_current_ua = std::fabs(static_cast<double>(*current_ua));
  const double voltage_uv_d = static_cast<double>(*voltage_uv);
  return (abs_current_ua * voltage_uv_d) / kPicoWattsPerWatt;
}

std::optional<bool> aggregate_ac_online(const std::vector<AcAdapterInfo> &adapters) noexcept {
  bool saw_offline = false;
  for (const auto &adapter : adapters) {
    if (adapter.online.has_value()) {
      if (*adapter.online) {
        return true;
      }
      saw_offline = true;
    }
  }
  if (saw_offline) {
    return false;
  }
  return std::nullopt;
}

void process_supply_entry(const std::filesystem::directory_entry &entry, PowerSnapshot &snapshot) {
  std::error_code entry_ec;
  if (!entry.is_directory(entry_ec) || entry_ec) {
    return;
  }

  const auto &entry_path = entry.path();
  const auto type = read_trimmed_line(entry_path / "type");
  if (!type.has_value()) {
    return;
  }

  const std::string name = entry_path.filename().string();
  if (*type == "Mains") {
    snapshot.ac_adapters.push_back(AcAdapterInfo{
        .name = name,
        .online = parse_online(entry_path),
    });
  } else if (*type == "Battery") {
    const auto raw_status = read_trimmed_line(entry_path / "status");
    const BatteryStatus status =
        raw_status.has_value() ? parse_battery_status(*raw_status) : BatteryStatus::Unknown;

    snapshot.batteries.push_back(BatteryInfo{
        .name = name,
        .status = status,
        .capacity_percent = parse_capacity(entry_path),
        .power_watts = parse_power_watts(entry_path),
    });
  }
}

} // namespace

std::string_view to_string(BatteryStatus status) noexcept {
  switch (status) {
  case BatteryStatus::Charging:
    return "Charging";
  case BatteryStatus::Discharging:
    return "Discharging";
  case BatteryStatus::Full:
    return "Full";
  case BatteryStatus::NotCharging:
    return "Not charging";
  case BatteryStatus::Unknown:
    return "Unknown";
  }
  return "Unknown";
}

BatteryStatus parse_battery_status(std::string_view text) noexcept {
  if (text == "Charging") {
    return BatteryStatus::Charging;
  }
  if (text == "Discharging") {
    return BatteryStatus::Discharging;
  }
  if (text == "Full") {
    return BatteryStatus::Full;
  }
  if (text == "Not charging") {
    return BatteryStatus::NotCharging;
  }
  return BatteryStatus::Unknown;
}

PowerSnapshot read_power_snapshot(const std::filesystem::path &sysfs_root) {
  PowerSnapshot snapshot;

  std::error_code ec;
  std::filesystem::directory_iterator it(sysfs_root, ec);
  if (ec) {
    return snapshot;
  }

  for (const std::filesystem::directory_iterator end; !ec && it != end; it.increment(ec)) {
    process_supply_entry(*it, snapshot);
  }

  std::sort(snapshot.ac_adapters.begin(), snapshot.ac_adapters.end(),
            [](const AcAdapterInfo &lhs, const AcAdapterInfo &rhs) { return lhs.name < rhs.name; });
  std::sort(snapshot.batteries.begin(), snapshot.batteries.end(),
            [](const BatteryInfo &lhs, const BatteryInfo &rhs) { return lhs.name < rhs.name; });

  snapshot.ac_online = aggregate_ac_online(snapshot.ac_adapters);
  return snapshot;
}

} // namespace wattguard
