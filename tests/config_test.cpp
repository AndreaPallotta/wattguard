#include "wattguard/config.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string_view>

int g_fail = 0;
#define WG_CHECK(c)                                                                                \
  if (!(c)) {                                                                                      \
    std::cerr << "FAIL config_test:" << __LINE__ << '\n';                                          \
    ++g_fail;                                                                                      \
  }

int main() {
  constexpr std::string_view kValid =
      "# comment\n[general]\ndefault_power_profile=\"balanced\"\ncooldown_seconds=45\n"
      "temp_hysteresis_c=4.5\npsi_hysteresis_pct=6\n[[rules]]\nname=\"thermal-guard\"\n"
      "priority=100\npower_state=\"any\"\nmin_temp_c=85\npower_profile=\"power-saver\" # c\n"
      "cgroup_slice=\"user.slice\"\ncgroup_cpu_weight=50\ncgroup_cpu_max=\"200000 1000000\"\n"
      "cgroup_memory_high=\"4G\"\n[[rules]]\nname=\"ac-build\"\npriority=40\npower_state=\"ac\"\n"
      "max_temp_c=80\nmin_psi_cpu_avg10=1\nmin_psi_mem_avg10=2\nmin_psi_io_avg10=3\n"
      "workloads=[\"build\",\"vm\"]\npower_profile=\"performance\"\n";
  const auto ok = wattguard::parse_config_toml(kValid);
  WG_CHECK(ok.errors.empty() && ok.config && ok.config->cooldown.count() == 45 &&
           ok.config->rules.size() == 2 && ok.config->rules[0].cgroup.cpu_weight == 50 &&
           ok.config->rules[0].cgroup.memory_high == "4G" &&
           ok.config->rules[1].workloads.size() == 2 &&
           ok.config->rules[1].workloads[0] == wattguard::WorkloadClass::Build);

  const auto tmp = std::filesystem::temp_directory_path() / ("wg_cfg_" + std::to_string(getpid()));
  std::filesystem::create_directories(tmp);
  const auto p = tmp / "config.toml";
  std::ofstream(p) << kValid;
  ::chmod(p.c_str(), 0644);
  const auto wo = tmp / "wo.toml";
  std::ofstream(wo) << kValid;
  ::chmod(wo.c_str(), 0666);
  ::mkfifo((tmp / "fifo.toml").c_str(), 0600);
  std::filesystem::create_symlink(p, tmp / "link.toml");
  WG_CHECK(wattguard::load_config_file(p).config && !wattguard::load_config_file(wo).config &&
           !wattguard::load_config_file(tmp / "x").config &&
           !wattguard::load_config_file(tmp).config &&
           !wattguard::load_config_file(tmp / "fifo.toml").config &&
           !wattguard::load_config_file(tmp / "link.toml").config);
  std::error_code ec;
  std::filesystem::remove_all(tmp, ec);

  for (const std::string_view s :
       {"[x]\na=1\n", "a=1\n", "[general]\nx=1\n", "[general]\ndefault_power_profile=\"x\"\n",
        "[general]\ncooldown_seconds=-1\n", "[general]\ntemp_hysteresis_c=-1\n",
        "[general]\npsi_hysteresis_pct=101\n",
        "[[rules]]\nname=\"r\"\npower_state=\"x\"\npower_profile=\"balanced\"\n",
        "[[rules]]\nname=\"r\"\nworkloads=[\"build\",]\npower_profile=\"balanced\"\n",
        "[[rules]]\nname=\"r\"\ncgroup_slice=\"../bad.slice\"\n",
        "[[rules]]\nname=\"r\"\ncgroup_cpu_max=\"bad\"\n",
        "[[rules]]\nname=\"r\"\ncgroup_memory_high=\"bad\"\n",
        "[[rules]]\nname=\"r\"\nmin_psi_io_avg10=105\npower_profile=\"balanced\"\n",
        "[[rules]]\nname=\"r\"\ncgroup_cpu_weight=0\n", "[[rules]]\npower_profile=\"balanced\"\n",
        "[[rules]]\nname=\"d\"\npower_profile=\"balanced\"\n[[rules]]\nname=\"d\"\npower_profile="
        "\"balanced\"\n",
        "[[rules]]\nname=\"r\"\nmin_temp_c=90\nmax_temp_c=80\npower_profile=\"balanced\"\n",
        "[[rules]]\nname=\"r\"\npriority=1\n"})
    WG_CHECK(!wattguard::parse_config_toml(s).config);
  return g_fail > 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}
