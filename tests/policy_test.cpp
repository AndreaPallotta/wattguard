#include "wattguard/policy.hpp"

#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string_view>

namespace {
int g_fail = 0;
#define WG_CHECK(c)                                                                                \
  if (!(c)) {                                                                                      \
    std::cerr << "FAIL policy_test:" << __LINE__ << '\n';                                          \
    ++g_fail;                                                                                      \
  }
wattguard::SystemTelemetry make_tel(bool ac, double temp_c, double psi_io = 0.0) {
  wattguard::SystemTelemetry t;
  t.power.ac_online = ac;
  t.thermal.sensors.push_back(
      {wattguard::ThermalSource::Hwmon, "k10temp", "Tctl", "temp1", temp_c});
  t.psi.io =
      wattguard::PsiResource{wattguard::PsiMetric{psi_io, psi_io, psi_io, 100}, std::nullopt};
  return t;
}
} // namespace

int main() {
  const auto cfg_res = wattguard::parse_config_toml(
      "[general]\ndefault_power_profile=\"balanced\"\ncooldown_seconds=30\ntemp_hysteresis_c=5\n"
      "psi_hysteresis_pct=5\n[[rules]]\nname=\"ac-build-boost\"\npriority=40\npower_state=\"ac\"\n"
      "max_temp_c=80\nworkloads=[\"build\"]\npower_profile=\"performance\"\n"
      "cgroup_slice=\"build.slice\"\ncgroup_cpu_weight=500\n[[rules]]\nname=\"thermal-guard\"\n"
      "priority=100\npower_state=\"any\"\nmin_temp_c=85\npower_profile=\"power-saver\"\n"
      "[[rules]]\nname=\"psi-io-relief\"\npriority=50\npower_state=\"any\"\nmin_psi_io_avg10=25\n"
      "power_profile=\"balanced\"\n");
  WG_CHECK(cfg_res.config.has_value());
  const auto &cfg = *cfg_res.config;
  const auto t0 = std::chrono::steady_clock::now();
  const auto s = [](int sec) { return std::chrono::seconds(sec); };

  const auto d1 = wattguard::evaluate_policy(cfg, make_tel(true, 86),
                                             {wattguard::WorkloadClass::Build}, {}, t0);
  const auto d2 =
      wattguard::evaluate_policy(cfg, make_tel(true, 82), {}, d1.next_state, t0 + s(35));
  const auto d3 =
      wattguard::evaluate_policy(cfg, make_tel(true, 79.9), {}, d2.next_state, t0 + s(70));
  WG_CHECK(d1.matched_rule == "thermal-guard" && d1.power_profile == "power-saver" &&
           !d1.held_by_hysteresis && d2.matched_rule == "thermal-guard" && d2.held_by_hysteresis &&
           !d3.matched_rule && d3.power_profile == "balanced");

  const auto p1 = wattguard::evaluate_policy(cfg, make_tel(true, 50, 26), {}, {}, t0);
  const auto p2 =
      wattguard::evaluate_policy(cfg, make_tel(true, 50, 21), {}, p1.next_state, t0 + s(35));
  const auto p3 =
      wattguard::evaluate_policy(cfg, make_tel(true, 50, 19), {}, p2.next_state, t0 + s(70));
  WG_CHECK(p1.matched_rule == "psi-io-relief" && p2.matched_rule == "psi-io-relief" &&
           p2.held_by_hysteresis && !p3.matched_rule);

  const auto c1 = wattguard::evaluate_policy(cfg, make_tel(true, 60),
                                             {wattguard::WorkloadClass::Build}, {}, t0);
  const auto c2 =
      wattguard::evaluate_policy(cfg, make_tel(true, 60), {}, c1.next_state, t0 + s(10));
  const auto c3 =
      wattguard::evaluate_policy(cfg, make_tel(true, 60), {}, c2.next_state, t0 + s(30));
  const auto c4 = wattguard::evaluate_policy(cfg, make_tel(true, 88), {}, c1.next_state, t0 + s(5));
  WG_CHECK(c1.matched_rule == "ac-build-boost" && c1.power_profile == "performance" &&
           c2.matched_rule == "ac-build-boost" && c2.held_by_cooldown && !c3.matched_rule &&
           !c3.held_by_cooldown && c4.matched_rule == "thermal-guard" && !c4.held_by_cooldown);

  WG_CHECK(wattguard::format_policy_explain_text(c1).find("ac-build-boost") != std::string::npos &&
           wattguard::format_policy_explain_json(c1).find("\"matched_rule\":\"ac-build-boost\"") !=
               std::string::npos);

  const std::array<std::string_view, 4> a1{"explain", "--config", "foo.toml", "--json"};
  const std::array<std::string_view, 2> a2{"--dry-run", "--config=bar.toml"};
  const std::array<std::string_view, 2> a3{"explain", "--config"};
  const auto pa1 = wattguard::parse_cli_args(a1), pa2 = wattguard::parse_cli_args(a2);
  WG_CHECK(pa1.options && pa1.options->command == wattguard::CliCommand::Explain &&
           pa1.options->json && pa1.options->config_path == "foo.toml" && pa2.options &&
           pa2.options->command == wattguard::CliCommand::Explain && pa2.options->dry_run &&
           pa2.options->config_path == "bar.toml" && !wattguard::parse_cli_args(a3).options);
  const auto n = wattguard::evaluate_policy(cfg, make_tel(true, 50, NAN), {}, {}, t0);
  WG_CHECK(!n.matched_rule);
  return g_fail > 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}
