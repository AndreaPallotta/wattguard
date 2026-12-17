#include "wattguard/cli.hpp"

#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>

namespace {

int g_failures = 0;

void check(bool cond, std::string_view expr, int line) {
  if (!cond) {
    std::cerr << "FAIL (line " << line << "): " << expr << '\n';
    ++g_failures;
  }
}

#define WG_CHECK(cond) check((cond), #cond, __LINE__)

void test_parse_interval_ms() {
  WG_CHECK(wattguard::parse_interval_ms("100ms") == std::chrono::milliseconds{100});
  WG_CHECK(wattguard::parse_interval_ms("500ms") == std::chrono::milliseconds{500});
  WG_CHECK(wattguard::parse_interval_ms("3600000ms") == std::chrono::milliseconds{3600000});
  WG_CHECK(wattguard::parse_interval_ms("1s") == std::chrono::milliseconds{1000});
  WG_CHECK(wattguard::parse_interval_ms("2s") == std::chrono::milliseconds{2000});
  WG_CHECK(wattguard::parse_interval_ms("3600s") == std::chrono::milliseconds{3600000});

  WG_CHECK(!wattguard::parse_interval_ms("").has_value());
  WG_CHECK(!wattguard::parse_interval_ms("99ms").has_value());
  WG_CHECK(!wattguard::parse_interval_ms("3600001ms").has_value());
  WG_CHECK(!wattguard::parse_interval_ms("0s").has_value());
  WG_CHECK(!wattguard::parse_interval_ms("3601s").has_value());
  WG_CHECK(!wattguard::parse_interval_ms("-1s").has_value());
  WG_CHECK(!wattguard::parse_interval_ms("100").has_value());
  WG_CHECK(!wattguard::parse_interval_ms("ms").has_value());
  WG_CHECK(!wattguard::parse_interval_ms("s").has_value());
  WG_CHECK(!wattguard::parse_interval_ms("abc").has_value());
  WG_CHECK(!wattguard::parse_interval_ms("1s2").has_value());
}

void test_parse_cli_args() {
  {
    const auto res = wattguard::parse_cli_args({});
    WG_CHECK(res.options.has_value() && res.options->command == wattguard::CliCommand::Help);
  }
  {
    const std::array<std::string_view, 1> args{"--help"};
    const auto res = wattguard::parse_cli_args(args);
    WG_CHECK(res.options.has_value() && res.options->command == wattguard::CliCommand::Help);
  }
  {
    const std::array<std::string_view, 1> args{"-V"};
    const auto res = wattguard::parse_cli_args(args);
    WG_CHECK(res.options.has_value() && res.options->command == wattguard::CliCommand::Version);
  }
  {
    const std::array<std::string_view, 2> args{"--version", "extra"};
    const auto res = wattguard::parse_cli_args(args);
    WG_CHECK(!res.options.has_value() && !res.error.empty());
  }
  {
    const std::array<std::string_view, 2> args{"status", "--json"};
    const auto res = wattguard::parse_cli_args(args);
    WG_CHECK(res.options.has_value() && res.options->command == wattguard::CliCommand::Status);
    WG_CHECK(res.options->json);
  }
  {
    const std::array<std::string_view, 2> args{"status", "--help"};
    const auto res = wattguard::parse_cli_args(args);
    WG_CHECK(res.options.has_value() && res.options->command == wattguard::CliCommand::Help);
  }
  {
    const std::array<std::string_view, 2> args{"status", "--bogus"};
    const auto res = wattguard::parse_cli_args(args);
    WG_CHECK(!res.options.has_value() && !res.error.empty());
  }
  {
    const std::array<std::string_view, 1> args{"watch"};
    const auto res = wattguard::parse_cli_args(args);
    WG_CHECK(res.options.has_value() && res.options->command == wattguard::CliCommand::Watch);
    WG_CHECK(!res.options->json);
    WG_CHECK(res.options->interval == wattguard::kDefaultWatchInterval);
  }
  {
    const std::array<std::string_view, 3> args{"watch", "--interval", "250ms"};
    const auto res = wattguard::parse_cli_args(args);
    WG_CHECK(res.options.has_value() && res.options->command == wattguard::CliCommand::Watch);
    WG_CHECK(res.options->interval == std::chrono::milliseconds{250});
  }
  {
    const std::array<std::string_view, 3> args{"watch", "--interval=2s", "--json"};
    const auto res = wattguard::parse_cli_args(args);
    WG_CHECK(res.options.has_value() && res.options->command == wattguard::CliCommand::Watch);
    WG_CHECK(res.options->json);
    WG_CHECK(res.options->interval == std::chrono::milliseconds{2000});
  }
  {
    const std::array<std::string_view, 3> args{"watch", "-i", "500ms"};
    const auto res = wattguard::parse_cli_args(args);
    WG_CHECK(res.options.has_value() && res.options->interval == std::chrono::milliseconds{500});
  }
  {
    const std::array<std::string_view, 2> args{"watch", "--interval"};
    const auto res = wattguard::parse_cli_args(args);
    WG_CHECK(!res.options.has_value() && !res.error.empty());
  }
  {
    const std::array<std::string_view, 3> args{"watch", "--interval", "bad"};
    const auto res = wattguard::parse_cli_args(args);
    WG_CHECK(!res.options.has_value() && !res.error.empty());
  }
  {
    const std::array<std::string_view, 1> args{"unknown"};
    const auto res = wattguard::parse_cli_args(args);
    WG_CHECK(!res.options.has_value() && !res.error.empty());
  }
}

void test_escape_json_string() {
  WG_CHECK(wattguard::escape_json_string("plain") == "\"plain\"");
  WG_CHECK(wattguard::escape_json_string("a\"b\\c") == "\"a\\\"b\\\\c\"");
  WG_CHECK(wattguard::escape_json_string("\b\f\n\r\t") == "\"\\b\\f\\n\\r\\t\"");
  WG_CHECK(wattguard::escape_json_string(std::string_view("\x01\x1f", 2)) == "\"\\u0001\\u001f\"");
}

void test_format_telemetry_json_and_text() {
  wattguard::SystemTelemetry full;
  full.power.ac_online = true;
  full.power.ac_adapters.push_back(wattguard::AcAdapterInfo{.name = "ADP0", .online = true});
  full.power.batteries.push_back(wattguard::BatteryInfo{
      .name = "BAT0",
      .status = wattguard::BatteryStatus::Charging,
      .capacity_percent = 85,
      .power_watts = 14.5,
  });
  full.thermal.sensors.push_back(wattguard::ThermalSensor{
      .source = wattguard::ThermalSource::Hwmon,
      .device = "k10temp",
      .label = "Tctl",
      .channel = "temp1",
      .temperature_c = 44.2,
  });
  full.psi.cpu = wattguard::PsiResource{
      .some = wattguard::PsiMetric{.avg10 = 1.5, .avg60 = 0.75, .avg300 = 0.25, .total_us = 1000},
      .full = std::nullopt,
  };
  full.psi.memory = wattguard::PsiResource{
      .some = wattguard::PsiMetric{.avg10 = 0.1, .avg60 = 0.2, .avg300 = 0.3, .total_us = 200},
      .full = wattguard::PsiMetric{.avg10 = 0.05, .avg60 = 0.1, .avg300 = 0.15, .total_us = 50},
  };

  const std::string json = wattguard::format_telemetry_json(full);
  WG_CHECK(json.find("\"ac_online\":true") != std::string::npos);
  WG_CHECK(json.find("\"name\":\"ADP0\"") != std::string::npos);
  WG_CHECK(json.find("\"status\":\"Charging\"") != std::string::npos);
  WG_CHECK(json.find("\"capacity_percent\":85") != std::string::npos);
  WG_CHECK(json.find("\"power_watts\":14.5") != std::string::npos);
  WG_CHECK(json.find("\"device\":\"k10temp\"") != std::string::npos);
  WG_CHECK(json.find("\"label\":\"Tctl\"") != std::string::npos);
  WG_CHECK(json.find("\"full\":null") != std::string::npos);
  WG_CHECK(json.find("\"io\":null") != std::string::npos);

  const std::string text = wattguard::format_telemetry_text(full);
  WG_CHECK(text.find("AC: online") != std::string::npos);
  WG_CHECK(text.find("BAT0: Charging, 85%, 14.50 W") != std::string::npos);
  WG_CHECK(text.find("k10temp/temp1 (Tctl): 44.2 C") != std::string::npos);
  WG_CHECK(text.find("cpu    some=1.50/0.75/0.25%") != std::string::npos);
  WG_CHECK(text.find("io     n/a") != std::string::npos);

  // Empty + non-finite double -> JSON null
  wattguard::SystemTelemetry empty;
  empty.thermal.sensors.push_back(wattguard::ThermalSensor{
      .source = wattguard::ThermalSource::ThermalZone,
      .device = "acpitz",
      .label = std::nullopt,
      .channel = "thermal_zone0",
      .temperature_c = std::numeric_limits<double>::quiet_NaN(),
  });
  const std::string empty_json = wattguard::format_telemetry_json(empty);
  WG_CHECK(empty_json.find("\"ac_online\":null") != std::string::npos);
  WG_CHECK(empty_json.find("\"label\":null") != std::string::npos);
  WG_CHECK(empty_json.find("\"temperature_c\":null") != std::string::npos);
  WG_CHECK(empty_json.find("\"cpu\":null") != std::string::npos);

  const std::string empty_text = wattguard::format_telemetry_text(wattguard::SystemTelemetry{});
  WG_CHECK(empty_text.find("AC: n/a") != std::string::npos);
  WG_CHECK(empty_text.find("Batteries: (none)") != std::string::npos);
  WG_CHECK(empty_text.find("Thermal:\n  (none)") != std::string::npos);

  const std::string help = wattguard::format_help();
  WG_CHECK(help.find("status") != std::string::npos);
  WG_CHECK(help.find("watch") != std::string::npos);
  WG_CHECK(help.find("--interval") != std::string::npos);
  WG_CHECK(help.find("--json") != std::string::npos);
}

} // namespace

int main() {
  test_parse_interval_ms();
  test_parse_cli_args();
  test_escape_json_string();
  test_format_telemetry_json_and_text();

  if (g_failures > 0) {
    std::cerr << g_failures << " check(s) failed\n";
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
