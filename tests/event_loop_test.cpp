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

class TempDir {
public:
  TempDir() {
    static int counter = 0;
    path_ = std::filesystem::temp_directory_path() /
            ("wattguard_eloop_test_" + std::to_string(getpid()) + "_" + std::to_string(counter++));
    std::filesystem::create_directories(path_);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }
  const std::filesystem::path &path() const noexcept {
    return path_;
  }

private:
  std::filesystem::path path_;
};

void write_str(const std::filesystem::path &path, std::string_view data) {
  std::ofstream out(path, std::ios::binary);
  out << data;
}

void test_unique_fd() {
  wattguard::UniqueFd empty;
  WG_CHECK(!empty.valid() && !static_cast<bool>(empty) && empty.get() == -1);
  std::array<int, 2> fds{-1, -1};
  WG_CHECK(::pipe(fds.data()) == 0);
  const int rfd = fds[0];
  const int wfd = fds[1];
  {
    wattguard::UniqueFd reader(rfd);
    wattguard::UniqueFd writer(wfd);
    WG_CHECK(reader.valid() && reader.get() == rfd);
    wattguard::UniqueFd moved(std::move(reader));
    WG_CHECK(!reader.valid() && moved.get() == rfd);
    wattguard::UniqueFd assigned;
    assigned = std::move(moved);
    WG_CHECK(!moved.valid() && assigned.get() == rfd);
    const int rel = writer.release();
    WG_CHECK(!writer.valid() && rel == wfd && ::fcntl(rel, F_GETFD) != -1);
    ::close(rel);
  }
  errno = 0;
  WG_CHECK(::fcntl(rfd, F_GETFD) == -1 && errno == EBADF);
}

void test_workload_and_cgroup_helpers() {
  using wattguard::WorkloadClass;
  WG_CHECK(wattguard::to_string(WorkloadClass::Build) == "build");
  WG_CHECK(wattguard::to_string(WorkloadClass::Vm) == "vm");
  WG_CHECK(wattguard::to_string(WorkloadClass::Browser) == "browser");
  WG_CHECK(wattguard::to_string(WorkloadClass::Other) == "other");
  WG_CHECK(wattguard::classify_workload("gcc") == WorkloadClass::Build);
  WG_CHECK(wattguard::classify_workload("clang++") == WorkloadClass::Build);
  WG_CHECK(wattguard::classify_workload("cargo") == WorkloadClass::Build);
  WG_CHECK(wattguard::classify_workload("ninja") == WorkloadClass::Build);
  WG_CHECK(wattguard::classify_workload("qemu-system-x86") == WorkloadClass::Vm);
  WG_CHECK(wattguard::classify_workload("vng") == WorkloadClass::Vm);
  WG_CHECK(wattguard::classify_workload("firefox") == WorkloadClass::Browser);
  WG_CHECK(wattguard::classify_workload("chromium") == WorkloadClass::Browser);
  WG_CHECK(wattguard::classify_workload("bash") == WorkloadClass::Other);
  WG_CHECK(wattguard::classify_workload("") == WorkloadClass::Other);
  WG_CHECK(wattguard::parse_cgroup_v2_path("0::/user.slice/app.scope\n") ==
           std::optional<std::string>("/user.slice/app.scope"));
  WG_CHECK(!wattguard::parse_cgroup_v2_path("1:name=systemd:/foo\n").has_value());

  TempDir proc;
  std::filesystem::create_directories(proc.path() / "1234");
  write_str(proc.path() / "1234" / "comm", "cargo\n");
  write_str(proc.path() / "1234" / "cgroup", "0::/user.slice/build.scope\n");
  std::filesystem::create_directories(proc.path() / "5678");
  write_str(proc.path() / "5678" / "comm", "bash\n");
  std::filesystem::create_directories(proc.path() / "not_a_pid");

  const auto procs = wattguard::scan_proc_workloads(proc.path());
  WG_CHECK(procs.size() == 2 && procs[0].pid == 1234U && procs[0].comm == "cargo");
  WG_CHECK(procs[0].workload == WorkloadClass::Build);
  WG_CHECK(procs[0].cgroup_path == std::optional<std::string>("/user.slice/build.scope"));
  WG_CHECK(procs[1].pid == 5678U && procs[1].workload == WorkloadClass::Other);
  WG_CHECK(!procs[1].cgroup_path.has_value());
}

void test_uevent_parsing_and_event_loop() {
  using namespace std::string_view_literals;
  constexpr std::string_view valid_uev =
      "change@/devices/ADP0\0ACTION=change\0DEVPATH=/devices/ADP0\0"
      "SUBSYSTEM=power_supply\0POWER_SUPPLY_NAME=ADP0\0"sv;
  const auto parsed = wattguard::parse_power_supply_uevent(valid_uev);
  WG_CHECK(parsed.has_value() && parsed->action == "change" && parsed->subsystem == "power_supply");
  WG_CHECK(parsed->devpath == "/devices/ADP0" && parsed->name == "ADP0");
  WG_CHECK(!wattguard::parse_power_supply_uevent("add@/devices/usb\0ACTION=add\0SUBSYSTEM=usb\0"sv)
                .has_value());
  WG_CHECK(!wattguard::parse_power_supply_uevent("").has_value());
  WG_CHECK(!wattguard::KmodClient::open_device("/tmp/wattguard_missing_dev_987654").has_value());

  wattguard::EventLoopConfig cfg;
  cfg.fallback_interval = std::chrono::milliseconds{100};
  cfg.kmod_device = "/tmp/wattguard_missing_dev_987654";
  cfg.enable_uevent = false;
  cfg.enable_psi_triggers = false;
  auto loop = wattguard::EventLoop::create(cfg);
  WG_CHECK(loop.has_value() && loop->degraded_kmod() && !loop->warnings().empty());

  bool saw_timer = false;
  const int rc = loop->run([&](const wattguard::ReactorEvent &ev) {
    if (ev.source == wattguard::EventSource::Timer) {
      saw_timer = true;
      return false;
    }
    return true;
  });
  WG_CHECK(rc == 0 && saw_timer);
}

} // namespace

int main() {
  test_unique_fd();
  test_workload_and_cgroup_helpers();
  test_uevent_parsing_and_event_loop();
  if (g_failures > 0) {
    std::cerr << g_failures << " check(s) failed\n";
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
