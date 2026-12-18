#include "wattguard/actuator.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {
int g_fail = 0;
#define WG_CHECK(c)                                                                                \
  do {                                                                                             \
    if (!(c)) {                                                                                    \
      std::cerr << "FAIL actuator_test:" << __LINE__ << '\n';                                      \
      ++g_fail;                                                                                    \
    }                                                                                              \
  } while (false)

struct MockState {
  std::string current = "balanced";
  int set_calls = 0;
  bool fail_set = false;
};

struct MockBackend final : wattguard::PowerProfileBackend {
  MockState &s;
  explicit MockBackend(MockState &st) : s(st) {}
  std::optional<std::string> get_active_profile(std::string &) override {
    return s.current;
  }
  bool set_active_profile(std::string_view p, std::string &err) override {
    if (s.fail_set) {
      err = "mock failure";
      return false;
    }
    ++s.set_calls;
    s.current = std::string(p);
    return true;
  }
};

std::string slurp(const std::filesystem::path &p) {
  std::ifstream in(p, std::ios::binary);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

void write_file(const std::filesystem::path &p, std::string_view text) {
  std::ofstream out(p, std::ios::binary | std::ios::trunc);
  out << text;
  out.close();
  ::chmod(p.c_str(), 0644);
}
} // namespace

int main() {
  MockState s1;
  {
    wattguard::PowerProfileActuator act(std::make_unique<MockBackend>(s1), false);
    wattguard::RollbackGuard guard;
    guard.add(act);

    wattguard::PolicyDecision d;
    d.power_profile = "balanced";
    WG_CHECK(act.apply(d).ok && s1.set_calls == 0);
    d.power_profile = "performance";
    WG_CHECK(act.apply(d).ok && s1.current == "performance" && s1.set_calls == 1);
    d.power_profile = "power-saver";
    WG_CHECK(act.apply(d).ok && s1.current == "power-saver" && s1.set_calls == 2 &&
             act.baseline_profile() == "balanced");
  }
  WG_CHECK(s1.current == "balanced" && s1.set_calls == 3);

  {
    MockState s_dry;
    wattguard::PowerProfileActuator dry(std::make_unique<MockBackend>(s_dry), true);
    wattguard::PolicyDecision d;
    d.power_profile = "performance";
    WG_CHECK(dry.apply(d).ok && s_dry.set_calls == 0 && s_dry.current == "balanced");
    WG_CHECK(dry.rollback().ok && s_dry.set_calls == 0);

    MockState s_ok;
    wattguard::PowerProfileActuator live(std::make_unique<MockBackend>(s_ok), false);
    {
      wattguard::RollbackGuard g_rel;
      g_rel.add(live);
      WG_CHECK(live.apply(d).ok && s_ok.current == "performance");
      g_rel.release();
      g_rel.add(dry);
    }
    WG_CHECK(s_ok.current == "performance");
    WG_CHECK(live.rollback().ok && s_ok.current == "balanced");
    s_ok.fail_set = true;
    WG_CHECK(!live.apply(d).ok);
  }

  const auto tmp = std::filesystem::temp_directory_path() / ("wg_cg_" + std::to_string(getpid()));
  const auto root = tmp / "cgroup";
  const auto slice = root / "user.slice" / "build.slice";
  std::filesystem::create_directories(slice);
  ::chmod(tmp.c_str(), 0755);
  ::chmod(root.c_str(), 0755);
  ::chmod((root / "user.slice").c_str(), 0755);
  ::chmod(slice.c_str(), 0755);
  write_file(slice / "cpu.weight", "100\n");
  write_file(slice / "io.weight", "default 100\n8:0 200\n");
  write_file(slice / "cpu.max", "max 100000\n");
  write_file(slice / "memory.high", "max\n");

  const auto outside = tmp / "outside";
  std::filesystem::create_directories(outside);
  write_file(outside / "cpu.weight", "untouched\n");
  std::filesystem::create_directory_symlink(outside, root / "escape.slice");
  std::filesystem::create_symlink(outside / "cpu.weight", slice / "link.weight");

  {
    wattguard::CgroupActuator cg(root, false);
    wattguard::RollbackGuard guard;
    guard.add(cg);

    wattguard::PolicyDecision d;
    d.power_profile = "performance";
    d.cgroup.slice = "user.slice/build.slice";
    d.cgroup.cpu_weight = 500;
    d.cgroup.io_weight = 300;
    d.cgroup.cpu_max = "200000 100000";
    d.cgroup.memory_high = "4G";
    WG_CHECK(cg.apply(d).ok);
    WG_CHECK(slurp(slice / "cpu.weight") == "500" && slurp(slice / "io.weight") == "default 300" &&
             slurp(slice / "cpu.max") == "200000 100000" && slurp(slice / "memory.high") == "4G");

    d.cgroup.cpu_weight = 250;
    WG_CHECK(cg.apply(d).ok && slurp(slice / "cpu.weight") == "250");

    for (const std::string bad_slice : {"", "../outside", "/etc", "user.slice/../outside",
                                        "escape.slice", "user.slice//build.slice"}) {
      wattguard::PolicyDecision bad;
      bad.power_profile = "balanced";
      bad.cgroup.slice = bad_slice;
      bad.cgroup.cpu_weight = 50;
      WG_CHECK(!cg.apply(bad).ok && slurp(outside / "cpu.weight") == "untouched\n");
    }
  }

  WG_CHECK(slurp(slice / "cpu.weight") == "100\n" &&
           slurp(slice / "io.weight") == "default 100\n8:0 200\n" &&
           slurp(slice / "cpu.max") == "max 100000\n" && slurp(slice / "memory.high") == "max\n");

  {
    wattguard::CgroupActuator cg_dry(root, true);
    wattguard::PolicyDecision d;
    d.cgroup.slice = "user.slice/build.slice";
    d.cgroup.cpu_weight = 999;
    WG_CHECK(cg_dry.apply(d).ok && slurp(slice / "cpu.weight") == "100\n" &&
             cg_dry.saved_baselines().empty() && cg_dry.rollback().ok);
  }

  const auto cfg = wattguard::parse_config_toml(
      "[[rules]]\nname=\"io\"\ncgroup_slice=\"build.slice\"\ncgroup_io_weight=250\n");
  WG_CHECK(cfg.config && cfg.config->rules[0].cgroup.io_weight == 250);

  std::error_code ec;
  std::filesystem::remove_all(tmp, ec);
  return g_fail > 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}
