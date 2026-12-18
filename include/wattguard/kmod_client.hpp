#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "wattguard/fd.hpp"
#include "wattguard/kmod_uapi.h"

namespace wattguard {

enum class WorkloadClass { Build, Vm, Browser, Other };

[[nodiscard]] std::string_view to_string(WorkloadClass cls) noexcept;
[[nodiscard]] WorkloadClass classify_workload(std::string_view comm) noexcept;
[[nodiscard]] std::optional<std::string> parse_cgroup_v2_path(std::string_view content);
[[nodiscard]] std::optional<std::string>
read_process_cgroup(std::uint32_t pid, const std::filesystem::path &proc_root = "/proc");

struct WorkloadProcess {
  std::uint32_t pid = 0;
  std::uint32_t tgid = 0;
  std::string comm;
  WorkloadClass workload = WorkloadClass::Other;
  std::optional<std::string> cgroup_path;
};

class KmodClient {
public:
  [[nodiscard]] static std::optional<KmodClient>
  open_device(const std::filesystem::path &device_path = WG_DEVICE_PATH);

  [[nodiscard]] int fd() const noexcept {
    return fd_.get();
  }
  [[nodiscard]] std::vector<struct wg_proc_event> drain_events(std::size_t max_events = 64);
  [[nodiscard]] std::optional<struct wg_kmod_stats> get_stats() const;

private:
  explicit KmodClient(UniqueFd fd) noexcept : fd_(std::move(fd)) {}
  UniqueFd fd_;
};

[[nodiscard]] std::vector<WorkloadProcess>
scan_proc_workloads(const std::filesystem::path &proc_root = "/proc");

} // namespace wattguard
