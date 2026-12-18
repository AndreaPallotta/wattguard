#include "wattguard/event_loop.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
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
struct TempDir {
  std::filesystem::path path;
  TempDir() {
    static int c = 0;
    path = std::filesystem::temp_directory_path() /
           ("wg_eloop_" + std::to_string(getpid()) + "_" + std::to_string(c++));
    std::filesystem::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};
} // namespace

int main() {
  wattguard::UniqueFd empty;
  WG_CHECK(!empty.valid() && !static_cast<bool>(empty) && empty.get() == -1);
  std::array<int, 2> fds{-1, -1};
  WG_CHECK(::pipe(fds.data()) == 0);
  const int rfd = fds[0];
  {
    wattguard::UniqueFd r(rfd), w(fds[1]);
    r.reset(r.get());
    wattguard::UniqueFd moved(std::move(r)), assigned;
    assigned = std::move(moved);
    const int rel = w.release();
    WG_CHECK(!r.valid() && !moved.valid() && assigned.get() == rfd && !w.valid() && rel == fds[1] &&
             ::fcntl(rel, F_GETFD) != -1);
    ::close(rel);
  }
  errno = 0;
  WG_CHECK(::fcntl(rfd, F_GETFD) == -1 && errno == EBADF);
  using wattguard::WorkloadClass;
  WG_CHECK(wattguard::to_string(WorkloadClass::Build) == "build" &&
           wattguard::to_string(WorkloadClass::Vm) == "vm" &&
           wattguard::to_string(WorkloadClass::Browser) == "browser" &&
           wattguard::to_string(WorkloadClass::Other) == "other" &&
           wattguard::classify_workload("gcc") == WorkloadClass::Build &&
           wattguard::classify_workload("cargo") == WorkloadClass::Build &&
           wattguard::classify_workload("qemu-system-x86") == WorkloadClass::Vm &&
           wattguard::classify_workload("firefox") == WorkloadClass::Browser &&
           wattguard::classify_workload("bash") == WorkloadClass::Other &&
           wattguard::parse_cgroup_v2_path("0::/user.slice/app.scope\n") ==
               std::optional<std::string>("/user.slice/app.scope") &&
           !wattguard::parse_cgroup_v2_path("1:name=systemd:/foo\n").has_value());
  TempDir proc;
  std::filesystem::create_directories(proc.path / "1234");
  std::ofstream(proc.path / "1234" / "comm") << "cargo\n";
  std::ofstream(proc.path / "1234" / "cgroup") << "0::/user.slice/build.scope\n";
  std::filesystem::create_directories(proc.path / "5678");
  std::ofstream(proc.path / "5678" / "comm") << "bash\n";
  std::filesystem::create_directories(proc.path / "not_a_pid");
  const auto procs = wattguard::scan_proc_workloads(proc.path);
  WG_CHECK(procs.size() == 2 && procs[0].pid == 1234U && procs[0].comm == "cargo" &&
           procs[0].workload == WorkloadClass::Build &&
           procs[0].cgroup_path == std::optional<std::string>("/user.slice/build.scope") &&
           procs[1].pid == 5678U && procs[1].workload == WorkloadClass::Other &&
           !procs[1].cgroup_path.has_value());
  using namespace std::string_view_literals;
  const auto parsed = wattguard::parse_power_supply_uevent(
      "change@/devices/ADP0\0ACTION=change\0DEVPATH=/devices/ADP0\0"
      "SUBSYSTEM=power_supply\0POWER_SUPPLY_NAME=ADP0\0"sv);
  WG_CHECK(parsed.has_value() && parsed->action == "change" &&
           parsed->subsystem == "power_supply" && parsed->devpath == "/devices/ADP0" &&
           parsed->name == "ADP0" &&
           !wattguard::parse_power_supply_uevent("add@/devices/usb\0ACTION=add\0SUBSYSTEM=usb\0"sv)
                .has_value() &&
           !wattguard::parse_power_supply_uevent("").has_value() &&
           !wattguard::KmodClient::open_device("/tmp/wattguard_missing_dev_987654").has_value());
  wattguard::EventLoopConfig cfg;
  cfg.fallback_interval = std::chrono::milliseconds{100};
  cfg.kmod_device = "/tmp/wattguard_missing_dev_987654";
  cfg.enable_uevent = false;
  cfg.enable_psi_triggers = false;
  auto loop = wattguard::EventLoop::create(cfg);
  bool saw_timer = false;
  const int rc = loop.has_value() ? loop->run([&](const wattguard::ReactorEvent &ev) {
    if (ev.source == wattguard::EventSource::Timer) {
      saw_timer = true;
      return false;
    }
    return true;
  })
                                  : 1;
  WG_CHECK(loop.has_value() && loop->degraded_kmod() && !loop->warnings().empty() && rc == 0 &&
           saw_timer);
  return g_failures > 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}
