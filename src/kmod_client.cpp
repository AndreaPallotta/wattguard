#include "wattguard/kmod_client.hpp"

#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <system_error>

namespace wattguard {
namespace {

constexpr std::size_t kMaxProcReadBytes = 1024;
constexpr std::string_view kWhitespace = " \t\r\n";

std::string_view trim_ascii(std::string_view text) noexcept {
  const auto first = text.find_first_not_of(kWhitespace);
  return first == std::string_view::npos
             ? std::string_view{}
             : text.substr(first, text.find_last_not_of(kWhitespace) - first + 1);
}

std::optional<std::string> read_bounded_proc_file(const std::filesystem::path &path) {
  const UniqueFd fd(::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
  struct stat st{};
  if (!fd.valid() || ::fstat(fd.get(), &st) != 0 || (st.st_mode & S_IFMT) != S_IFREG) {
    return std::nullopt;
  }
  std::array<char, kMaxProcReadBytes + 1> buf{};
  std::size_t total = 0;
  for (bool done = false; !done && total < buf.size();) {
    const ssize_t n = ::read(fd.get(), buf.data() + total, buf.size() - total);
    if (n > 0) {
      total += static_cast<std::size_t>(n);
    } else if (n == 0 || errno != EINTR) {
      if (n < 0) {
        return std::nullopt;
      }
      done = true;
    }
  }
  return total <= kMaxProcReadBytes ? std::optional<std::string>(std::string(buf.data(), total))
                                    : std::nullopt;
}

void collect_proc_entry(const std::filesystem::directory_entry &entry,
                        const std::filesystem::path &proc_root, std::vector<WorkloadProcess> &out) {
  std::error_code ec;
  if (entry.is_symlink(ec) || ec || !entry.is_directory(ec) || ec)
    return;
  const std::string name = entry.path().filename().string();
  std::uint32_t pid = 0;
  const char *const end = name.data() + name.size();
  const auto [ptr, p_ec] = std::from_chars(name.data(), end, pid);
  const auto raw = (!name.empty() && p_ec == std::errc{} && ptr == end && pid > 0U)
                       ? read_bounded_proc_file(entry.path() / "comm")
                       : std::nullopt;
  const std::string comm = raw.has_value() ? std::string(trim_ascii(*raw)) : std::string{};
  if (!comm.empty()) {
    out.push_back(WorkloadProcess{pid, pid, comm, classify_workload(comm),
                                  read_process_cgroup(pid, proc_root)});
  }
}

} // namespace

std::string_view to_string(WorkloadClass cls) noexcept {
  switch (cls) {
  case WorkloadClass::Build:
    return "build";
  case WorkloadClass::Vm:
    return "vm";
  case WorkloadClass::Browser:
    return "browser";
  case WorkloadClass::Other:
    return "other";
  }
  return "other";
}

WorkloadClass classify_workload(std::string_view comm) noexcept {
  constexpr std::array<std::string_view, 18> kBuild = {
      "gcc",   "g++",   "cc1", "cc1plus", "clang", "clang++", "rustc", "cargo", "make",
      "ninja", "cmake", "ld",  "lld",     "mold",  "ar",      "as",    "javac", "go"};
  constexpr std::array<std::string_view, 9> kVm = {
      "qemu-system-x86", "qemu-system-aar", "qemu-kvm", "VBoxHeadless",
      "VirtualBoxVM",    "virtiofsd",       "vng",      "dockerd",
      "containerd"};
  constexpr std::array<std::string_view, 9> kBrowser = {
      "firefox",     "firefox-bin", "chromium",    "chrome",         "brave",
      "vivaldi-bin", "zen-bin",     "Web Content", "Isolated Web Co"};
  if (std::find(kBuild.begin(), kBuild.end(), comm) != kBuild.end())
    return WorkloadClass::Build;
  if (std::find(kVm.begin(), kVm.end(), comm) != kVm.end())
    return WorkloadClass::Vm;
  if (std::find(kBrowser.begin(), kBrowser.end(), comm) != kBrowser.end())
    return WorkloadClass::Browser;
  return WorkloadClass::Other;
}

std::optional<std::string> parse_cgroup_v2_path(std::string_view content) {
  for (std::size_t pos = 0; pos < content.size();) {
    const auto nl = content.find('\n', pos);
    const auto line = trim_ascii(nl == std::string_view::npos ? content.substr(pos)
                                                              : content.substr(pos, nl - pos));
    if (line.starts_with("0::")) {
      const auto path = trim_ascii(line.substr(3));
      if (!path.empty()) {
        return std::string(path);
      }
    }
    pos = (nl == std::string_view::npos) ? content.size() : nl + 1;
  }
  return std::nullopt;
}

std::optional<std::string> read_process_cgroup(std::uint32_t pid,
                                               const std::filesystem::path &proc_root) {
  const auto content = read_bounded_proc_file(proc_root / std::to_string(pid) / "cgroup");
  return content.has_value() ? parse_cgroup_v2_path(*content) : std::nullopt;
}

std::optional<KmodClient> KmodClient::open_device(const std::filesystem::path &device_path) {
  UniqueFd fd(::open(device_path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW));
  struct stat st{};
  if (!fd.valid() || ::fstat(fd.get(), &st) != 0 || (st.st_mode & S_IFMT) != S_IFCHR) {
    return std::nullopt;
  }
  return KmodClient(std::move(fd));
}

std::vector<struct wg_proc_event> KmodClient::drain_events(std::size_t max_events) {
  std::vector<struct wg_proc_event> events;
  for (bool done = !fd_.valid(); !done && events.size() < max_events;) {
    struct wg_proc_event ev{};
    const ssize_t n = ::read(fd_.get(), &ev, sizeof(ev));
    if (n == static_cast<ssize_t>(sizeof(ev))) {
      ev.comm[WG_COMM_LEN - 1U] = '\0';
      events.push_back(ev);
    } else if (!(n < 0 && errno == EINTR)) {
      done = true;
    }
  }
  return events;
}

std::optional<struct wg_kmod_stats> KmodClient::get_stats() const {
  struct wg_kmod_stats stats{};
  if (!fd_.valid() || ::ioctl(fd_.get(), WG_IOC_GET_STATS, &stats) != 0) {
    return std::nullopt;
  }
  return stats;
}

std::vector<WorkloadProcess> scan_proc_workloads(const std::filesystem::path &proc_root) {
  std::vector<WorkloadProcess> result;
  std::error_code ec;
  std::filesystem::directory_iterator it(proc_root, ec);
  for (const std::filesystem::directory_iterator end; !ec && it != end; it.increment(ec)) {
    collect_proc_entry(*it, proc_root, result);
  }
  std::sort(result.begin(), result.end(),
            [](const WorkloadProcess &a, const WorkloadProcess &b) { return a.pid < b.pid; });
  return result;
}

} // namespace wattguard
