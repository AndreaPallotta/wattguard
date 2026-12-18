#include "wattguard/policy.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <locale>
#include <numeric>
#include <sstream>

namespace wattguard {
namespace {

struct Metrics {
  std::optional<bool> ac;
  std::optional<double> max_temp, psi_cpu, psi_mem, psi_io;
};

Metrics extract_metrics(const SystemTelemetry &t) noexcept {
  Metrics m{t.power.ac_online, std::nullopt, std::nullopt, std::nullopt, std::nullopt};
  for (const auto &s : t.thermal.sensors)
    if (std::isfinite(s.temperature_c) && (!m.max_temp || s.temperature_c > *m.max_temp))
      m.max_temp = s.temperature_c;
  auto fin = [](const std::optional<PsiResource> &r) {
    return (r && r->some && std::isfinite(r->some->avg10)) ? std::optional<double>(r->some->avg10)
                                                           : std::nullopt;
  };
  m.psi_cpu = fin(t.psi.cpu);
  m.psi_mem = fin(t.psi.memory);
  m.psi_io = fin(t.psi.io);
  return m;
}

std::string check_rule(const PolicyRule &r, const Metrics &m,
                       const std::vector<WorkloadClass> &active, double thyst, double physt) {
  auto pfail = [&](std::optional<double> th, std::optional<double> v) {
    return th && (!v || !std::isfinite(*v) || *v < std::max(0.0, *th - physt));
  };
  if (r.power_state == PowerStateMatch::Ac && m.ac != std::optional<bool>(true))
    return "power_state != ac";
  if (r.power_state == PowerStateMatch::Battery && m.ac != std::optional<bool>(false))
    return "power_state != battery";
  if ((r.min_temp_c || r.max_temp_c) && !m.max_temp)
    return "no thermal sensor reading";
  if (r.min_temp_c && *m.max_temp < (*r.min_temp_c - thyst))
    return "max_temp_c below min";
  if (r.max_temp_c && *m.max_temp > (*r.max_temp_c + thyst))
    return "max_temp_c above max";
  if (pfail(r.min_psi_cpu_avg10, m.psi_cpu) || pfail(r.min_psi_mem_avg10, m.psi_mem) ||
      pfail(r.min_psi_io_avg10, m.psi_io))
    return "psi avg10 below threshold";
  if (!r.workloads.empty() && std::none_of(r.workloads.begin(), r.workloads.end(), [&](auto w) {
        return std::find(active.begin(), active.end(), w) != active.end();
      }))
    return "workload inactive";
  return {};
}

std::string jopt(const std::optional<std::string> &v) {
  return v ? escape_json_string(*v) : "null";
}

} // namespace

PolicyDecision evaluate_policy(const PolicyConfig &config, const SystemTelemetry &telemetry,
                               const std::vector<WorkloadClass> &active_workloads,
                               const PolicyState &prev_state,
                               std::chrono::steady_clock::time_point now) {
  const Metrics m = extract_metrics(telemetry);
  std::vector<std::size_t> order(config.rules.size());
  std::iota(order.begin(), order.end(), 0);
  std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
    return config.rules[a].priority > config.rules[b].priority;
  });

  auto clamp_h = [](double h) { return (std::isfinite(h) && h > 0.0) ? h : 0.0; };
  const double th = clamp_h(config.temp_hysteresis_c), ph = clamp_h(config.psi_hysteresis_pct);
  PolicyDecision dec;
  std::optional<std::size_t> cand, prev_idx;
  for (const std::size_t idx : order) {
    const auto &r = config.rules[idx];
    if (prev_state.active_rule == r.name)
      prev_idx = idx;
    const std::string err = check_rule(r, m, active_workloads, 0.0, 0.0);
    bool ok = err.empty(), hyst = false;
    std::string reason = ok ? "matched" : err;
    if (!ok && prev_state.active_rule == r.name &&
        check_rule(r, m, active_workloads, th, ph).empty()) {
      ok = true;
      hyst = true;
      reason = "held by hysteresis";
    }
    dec.trace.push_back(RuleTrace{r.name, r.priority, ok, std::move(reason)});
    if (ok && !cand) {
      cand = idx;
      dec.held_by_hysteresis = hyst;
    }
  }

  std::optional<std::size_t> chosen = cand;
  const std::optional<std::string> cand_name =
      cand ? std::optional<std::string>(config.rules[*cand].name) : std::nullopt;
  const int cand_p = cand ? config.rules[*cand].priority : std::numeric_limits<int>::min();
  const int prev_p = prev_idx ? config.rules[*prev_idx].priority : std::numeric_limits<int>::min();
  if (prev_state.has_transitioned && (!prev_state.active_rule || prev_idx.has_value()) &&
      cand_name != prev_state.active_rule && now >= prev_state.last_transition &&
      (now - prev_state.last_transition) < config.cooldown && (!cand || cand_p <= prev_p)) {
    chosen = prev_idx;
    dec.held_by_cooldown = true;
    dec.held_by_hysteresis = false;
  }

  dec.power_profile = config.default_power_profile;
  if (chosen) {
    dec.matched_rule = config.rules[*chosen].name;
    dec.power_profile = config.rules[*chosen].power_profile.value_or(config.default_power_profile);
    dec.cgroup = config.rules[*chosen].cgroup;
  }
  dec.next_state = (dec.matched_rule != prev_state.active_rule || !prev_state.has_transitioned)
                       ? PolicyState{dec.matched_rule, now, true}
                       : prev_state;
  return dec;
}

std::string format_policy_explain_text(const PolicyDecision &d) {
  std::ostringstream out;
  out.imbue(std::locale::classic());
  out << "Policy Decision (dry-run):\n  Matched rule: " << d.matched_rule.value_or("(default)")
      << "\n  Power profile: " << d.power_profile
      << "\n  Held by hysteresis: " << (d.held_by_hysteresis ? "yes" : "no")
      << "\n  Held by cooldown: " << (d.held_by_cooldown ? "yes" : "no") << '\n';
  if (!d.cgroup.empty()) {
    out << "  Cgroup override: slice=" << (d.cgroup.slice.empty() ? "(default)" : d.cgroup.slice)
        << (d.cgroup.cpu_weight ? " cpu.weight=" + std::to_string(*d.cgroup.cpu_weight) : "")
        << (d.cgroup.io_weight ? " io.weight=" + std::to_string(*d.cgroup.io_weight) : "")
        << (d.cgroup.cpu_max ? " cpu.max=\"" + *d.cgroup.cpu_max + '"' : "")
        << (d.cgroup.memory_high ? " memory.high=" + *d.cgroup.memory_high : "") << '\n';
  }
  out << "Rule Evaluation Trace:\n" << (d.trace.empty() ? "  (no rules configured)\n" : "");
  for (const auto &t : d.trace)
    out << "  [" << (t.matched ? "MATCH" : "SKIP ") << "] " << t.rule_name
        << " (prio=" << t.priority << "): " << t.reason << '\n';
  return out.str();
}

std::string format_policy_explain_json(const PolicyDecision &d) {
  std::ostringstream out;
  out.imbue(std::locale::classic());
  out << "{\"matched_rule\":" << jopt(d.matched_rule)
      << ",\"power_profile\":" << escape_json_string(d.power_profile)
      << ",\"held_by_hysteresis\":" << (d.held_by_hysteresis ? "true" : "false")
      << ",\"held_by_cooldown\":" << (d.held_by_cooldown ? "true" : "false") << ",\"cgroup\":"
      << (d.cgroup.empty()
              ? "null"
              : "{\"slice\":" + escape_json_string(d.cgroup.slice) + ",\"cpu_weight\":" +
                    (d.cgroup.cpu_weight ? std::to_string(*d.cgroup.cpu_weight) : "null") +
                    ",\"io_weight\":" +
                    (d.cgroup.io_weight ? std::to_string(*d.cgroup.io_weight) : "null") +
                    ",\"cpu_max\":" + jopt(d.cgroup.cpu_max) +
                    ",\"memory_high\":" + jopt(d.cgroup.memory_high) + "}")
      << ",\"trace\":[";
  for (std::size_t i = 0; i < d.trace.size(); ++i)
    out << (i > 0 ? "," : "") << "{\"rule_name\":" << escape_json_string(d.trace[i].rule_name)
        << ",\"priority\":" << d.trace[i].priority
        << ",\"matched\":" << (d.trace[i].matched ? "true" : "false")
        << ",\"reason\":" << escape_json_string(d.trace[i].reason) << '}';
  out << "]}\n";
  return out.str();
}

} // namespace wattguard
