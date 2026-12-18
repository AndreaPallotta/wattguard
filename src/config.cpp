#include "wattguard/config.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <set>

#include "wattguard/fd.hpp"

namespace wattguard {
namespace {

constexpr std::size_t kMaxConfigBytes = 65536;

std::string_view trim(std::string_view s) noexcept {
  const auto a = s.find_first_not_of(" \t\r\n");
  return a == std::string_view::npos ? std::string_view{}
                                     : s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
}

std::string_view strip_comment(std::string_view line) noexcept {
  bool q = false;
  for (std::size_t i = 0; i < line.size(); ++i) {
    if (line[i] == '\\' && q && i + 1 < line.size())
      ++i;
    else if (line[i] == '"')
      q = !q;
    else if (line[i] == '#' && !q)
      return trim(line.substr(0, i));
  }
  return trim(line);
}

std::optional<std::string> unquote(std::string_view raw) {
  const auto s = trim(raw);
  if (s.size() < 2 || s.front() != '"' || s.back() != '"')
    return std::nullopt;
  std::string out;
  for (std::size_t i = 1; i + 1 < s.size(); ++i) {
    if (s[i] != '\\')
      out.push_back(s[i]);
    else if (i + 2 >= s.size())
      return std::nullopt;
    else
      out.push_back(s[++i]);
  }
  return out;
}

template <typename T> bool read_num(std::string_view raw, T lo, T hi, T &out) noexcept {
  const auto s = trim(raw);
  T v{};
  const auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
  if (s.empty() || ec != std::errc{} || p != s.data() + s.size() || v < lo || v > hi)
    return false;
  if constexpr (std::is_floating_point_v<T>)
    if (!std::isfinite(v))
      return false;
  out = v;
  return true;
}

bool set_profile(std::string &dst, std::string_view v) {
  const auto s = unquote(v);
  if (!s || (*s != "power-saver" && *s != "balanced" && *s != "performance"))
    return false;
  dst = *s;
  return true;
}

bool is_digs(std::string_view s) noexcept {
  return !s.empty() && s.find_first_not_of("0123456789") == std::string_view::npos;
}

bool valid_cgroup_val(std::string_view k, std::string_view v) noexcept {
  constexpr auto npos = std::string_view::npos;
  if (k == "cgroup_slice")
    return v.size() > 6 && v.ends_with(".slice") && v.find("..") == npos &&
           v.find_first_not_of(
               "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.@-") == npos;
  if (k == "cgroup_cpu_max") {
    const auto sp = v.find(' ');
    const auto per = (sp != npos) ? v.substr(sp + 1) : std::string_view{};
    return sp != npos && (v.substr(0, sp) == "max" || is_digs(v.substr(0, sp))) && is_digs(per) &&
           per.find_first_not_of('0') != npos;
  }
  if (k == "cgroup_memory_high")
    return v == "max" || is_digs(v) ||
           (std::string_view("KMGT").find(v.back()) != npos && is_digs(v.substr(0, v.size() - 1)));
  return true;
}

bool parse_workloads(std::string_view raw, std::vector<WorkloadClass> &out) {
  const auto s = trim(raw);
  if (s.size() < 2 || s.front() != '[' || s.back() != ']')
    return false;
  out.clear();
  for (auto in = trim(s.substr(1, s.size() - 2)); !in.empty();) {
    const auto c = in.find(',');
    const auto it = unquote(c == std::string_view::npos ? in : in.substr(0, c));
    if (it != "build" && it != "vm" && it != "browser" && it != "other")
      return false;
    out.push_back(it == "build"     ? WorkloadClass::Build
                  : it == "vm"      ? WorkloadClass::Vm
                  : it == "browser" ? WorkloadClass::Browser
                                    : WorkloadClass::Other);
    if (c == std::string_view::npos) {
      in = {};
    } else {
      in = trim(in.substr(c + 1));
      if (in.empty())
        return false;
    }
  }
  return true;
}

bool apply_general_kv(PolicyConfig &c, std::string_view k, std::string_view v) {
  if (k == "default_power_profile")
    return set_profile(c.default_power_profile, v);
  if (k == "cooldown_seconds") {
    int sec = 0;
    return read_num<int>(v, 0, 86400, sec) ? ((c.cooldown = std::chrono::seconds{sec}), true)
                                           : false;
  }
  return k == "temp_hysteresis_c"
             ? read_num<double>(v, 0.0, 50.0, c.temp_hysteresis_c)
             : (k == "psi_hysteresis_pct" && read_num<double>(v, 0.0, 100.0, c.psi_hysteresis_pct));
}

bool apply_rule_kv(PolicyRule &r, std::string_view k, std::string_view v) {
  using M = std::optional<double> PolicyRule::*;
  for (const auto &[fk, fm, fhi] : std::array<std::tuple<std::string_view, M, double>, 5>{{
           {"min_temp_c", &PolicyRule::min_temp_c, 1000.0},
           {"max_temp_c", &PolicyRule::max_temp_c, 1000.0},
           {"min_psi_cpu_avg10", &PolicyRule::min_psi_cpu_avg10, 100.0},
           {"min_psi_mem_avg10", &PolicyRule::min_psi_mem_avg10, 100.0},
           {"min_psi_io_avg10", &PolicyRule::min_psi_io_avg10, 100.0},
       }}) {
    if (double d = 0.0; k == fk) {
      if (!read_num<double>(v, fhi > 100.0 ? -273.15 : 0.0, fhi, d))
        return false;
      r.*fm = d;
      return true;
    }
  }
  if (k == "name" || k == "cgroup_slice" || k == "cgroup_cpu_max" || k == "cgroup_memory_high") {
    const auto s = unquote(v);
    if (!s || s->empty() || !valid_cgroup_val(k, *s))
      return false;
    if (k == "name")
      r.name = *s;
    else if (k == "cgroup_slice")
      r.cgroup.slice = *s;
    else if (k == "cgroup_cpu_max")
      r.cgroup.cpu_max = *s;
    else
      r.cgroup.memory_high = *s;
    return true;
  }
  if (int n = 0; k == "priority" && read_num<int>(v, -1000000, 1000000, n))
    return (r.priority = n), true;
  if (int n = 0; k == "cgroup_cpu_weight" && read_num<int>(v, 1, 10000, n))
    return (r.cgroup.cpu_weight = n), true;
  if (int n = 0; k == "cgroup_io_weight" && read_num<int>(v, 1, 10000, n))
    return (r.cgroup.io_weight = n), true;
  if (k == "workloads")
    return parse_workloads(v, r.workloads);
  if (k == "power_profile") {
    std::string p;
    return set_profile(p, v) ? ((r.power_profile = std::move(p)), true) : false;
  }
  if (const auto s = unquote(v);
      k == "power_state" && (s == "any" || s == "ac" || s == "battery")) {
    r.power_state = s == "ac" ? PowerStateMatch::Ac
                              : (s == "battery" ? PowerStateMatch::Battery : PowerStateMatch::Any);
    return true;
  }
  return false;
}

} // namespace

ConfigParseResult parse_config_toml(std::string_view content) {
  ConfigParseResult res;
  PolicyConfig cfg;
  enum class Sec { None, General, Rule } sec = Sec::None;
  std::size_t ln = 0;
  for (std::size_t pos = 0; pos < content.size();) {
    ++ln;
    const auto nl = content.find('\n', pos);
    const auto line = strip_comment(nl == std::string_view::npos ? content.substr(pos)
                                                                 : content.substr(pos, nl - pos));
    pos = (nl == std::string_view::npos) ? content.size() : nl + 1;
    if (!line.empty()) {
      if (line == "[general]")
        sec = Sec::General;
      else if (line == "[[rules]]") {
        sec = Sec::Rule;
        cfg.rules.emplace_back();
      } else if (line.front() == '[')
        res.errors.push_back("line " + std::to_string(ln) + ": bad sec");
      else if (const auto eq = line.find('='); eq == std::string_view::npos || sec == Sec::None)
        res.errors.push_back("line " + std::to_string(ln) + ": syntax");
      else if (const auto k = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
               !(sec == Sec::General ? apply_general_kv(cfg, k, v)
                                     : apply_rule_kv(cfg.rules.back(), k, v)))
        res.errors.push_back("line " + std::to_string(ln) + ": bad '" + std::string(k) + "'");
    }
  }
  std::set<std::string> seen;
  for (std::size_t i = 0; i < cfg.rules.size(); ++i) {
    const auto &r = cfg.rules[i];
    if (r.name.empty() || !seen.insert(r.name).second)
      res.errors.push_back("rule " + std::to_string(i + 1) + ": missing or duplicate name");
    if ((r.min_temp_c && r.max_temp_c && *r.min_temp_c > *r.max_temp_c) ||
        (!r.power_profile && r.cgroup.empty()))
      res.errors.push_back("rule '" + r.name + "': invalid bounds or missing action");
  }
  if (res.errors.empty())
    res.config = std::move(cfg);
  return res;
}

ConfigParseResult load_config_file(const std::filesystem::path &path) {
  ConfigParseResult res;
  const UniqueFd fd(::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
  struct stat st{};
  const uid_t euid = ::geteuid();
  if (!fd.valid() || ::fstat(fd.get(), &st) != 0 || (st.st_mode & S_IFMT) != S_IFREG ||
      (st.st_mode & (S_IWGRP | S_IWOTH)) != 0 ||
      (st.st_uid != 0 && (euid == 0 || st.st_uid != euid)))
    return (res.errors.push_back("unable to open secure file: " + path.string()), res);
  std::string buf(kMaxConfigBytes + 1, '\0');
  std::size_t total = 0;
  ssize_t n = 0;
  while (total < buf.size() &&
         ((n = ::read(fd.get(), buf.data() + total, buf.size() - total)) > 0 ||
          (n < 0 && errno == EINTR)))
    total += n > 0 ? static_cast<std::size_t>(n) : 0;
  if (n < 0 || total > kMaxConfigBytes)
    return (res.errors.push_back("read error or >64KiB: " + path.string()), res);
  buf.resize(total);
  return parse_config_toml(buf);
}

std::optional<std::filesystem::path> find_default_config_path() {
  std::error_code ec;
  auto reg = [&](const auto &p) { return std::filesystem::is_regular_file(p, ec) && !ec; };
  if (::geteuid() != 0 && ::geteuid() == ::getuid())
    if (const char *h = std::getenv("HOME"); h && h[0])
      if (auto u = std::filesystem::path(h) / ".config/wattguard/config.toml"; reg(u))
        return u;
  const std::filesystem::path sys = "/etc/wattguard/config.toml";
  return reg(sys) ? std::optional<std::filesystem::path>(sys) : std::nullopt;
}

} // namespace wattguard
