#include "wattguard/kmod_uapi.h"

#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <iostream>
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

class ScopedFd {
public:
  explicit ScopedFd(int fd) noexcept : fd_(fd) {}
  ~ScopedFd() {
    if (fd_ >= 0) {
      ::close(fd_);
    }
  }
  ScopedFd(const ScopedFd &) = delete;
  ScopedFd &operator=(const ScopedFd &) = delete;

  [[nodiscard]] int get() const noexcept {
    return fd_;
  }

private:
  int fd_ = -1;
};

} // namespace

int main() {
  const ScopedFd fd(::open(WG_DEVICE_PATH, O_RDONLY | O_CLOEXEC));
  if (fd.get() < 0) {
    std::cerr << "FAIL: open(" << WG_DEVICE_PATH << ") failed: " << std::strerror(errno) << '\n';
    return EXIT_FAILURE;
  }

  // Non-seekable device
  errno = 0;
  WG_CHECK(::lseek(fd.get(), 0, SEEK_SET) == -1 && errno == ESPIPE);

  // Short read rejected with -EINVAL
  std::array<char, sizeof(struct wg_proc_event) - 1> small_buf{};
  errno = 0;
  WG_CHECK(::read(fd.get(), small_buf.data(), small_buf.size()) == -1 && errno == EINVAL);

  // Null user pointer exercises kernel copy_to_user -> -EFAULT without ASan libc intercept
  errno = 0;
  WG_CHECK(::syscall(SYS_read, fd.get(), static_cast<void *>(nullptr),
                     sizeof(struct wg_proc_event)) == -1 &&
           errno == EFAULT);

  // Valid read returns populated WG_EVENT_HEARTBEAT
  struct wg_proc_event ev{};
  const ssize_t nread = ::read(fd.get(), &ev, sizeof(ev));
  WG_CHECK(nread == static_cast<ssize_t>(sizeof(ev)));
  WG_CHECK(ev.timestamp_ns > 0U);
  WG_CHECK(ev.pid == static_cast<std::uint32_t>(::getpid()));
  WG_CHECK(ev.tgid == static_cast<std::uint32_t>(::getpid()));
  WG_CHECK(ev.event_type == WG_EVENT_HEARTBEAT);
  WG_CHECK(ev.reserved == 0U);
  const std::size_t comm_len = ::strnlen(ev.comm, sizeof(ev.comm));
  WG_CHECK(comm_len > 0U && comm_len < sizeof(ev.comm));

  // WG_IOC_GET_STATS reports active open + read counters
  struct wg_kmod_stats stats{};
  WG_CHECK(::ioctl(fd.get(), WG_IOC_GET_STATS, &stats) == 0);
  WG_CHECK(stats.abi_version == WG_KMOD_ABI_VERSION);
  WG_CHECK(stats.active_opens >= 1U);
  WG_CHECK(stats.total_opens >= 1U);
  WG_CHECK(stats.total_reads >= 1U);
  WG_CHECK(stats.events_emitted >= 1U);
  WG_CHECK(stats.events_dropped == 0U);

  // Null pointer to WG_IOC_GET_STATS returns -EFAULT
  errno = 0;
  WG_CHECK(::syscall(SYS_ioctl, fd.get(), static_cast<unsigned long>(WG_IOC_GET_STATS),
                     static_cast<void *>(nullptr)) == -1 &&
           errno == EFAULT);

  // WG_IOC_RESET_STATS clears cumulative counters while preserving active_opens
  WG_CHECK(::ioctl(fd.get(), WG_IOC_RESET_STATS) == 0);
  struct wg_kmod_stats reset_stats{};
  WG_CHECK(::ioctl(fd.get(), WG_IOC_GET_STATS, &reset_stats) == 0);
  WG_CHECK(reset_stats.active_opens >= 1U);
  WG_CHECK(reset_stats.total_reads == 0U);
  WG_CHECK(reset_stats.events_emitted == 0U);

  // Unknown ioctl returns -ENOTTY
  constexpr unsigned long kInvalidIoctl = (static_cast<unsigned long>(WG_IOC_MAGIC) << 8U) | 99U;
  errno = 0;
  WG_CHECK(::ioctl(fd.get(), kInvalidIoctl) == -1 && errno == ENOTTY);

  if (g_failures > 0) {
    std::cerr << g_failures << " check(s) failed\n";
    return EXIT_FAILURE;
  }
  std::cout << "kmod_smoke_test passed (pid=" << ev.pid << ", comm=" << ev.comm << ")\n";
  return EXIT_SUCCESS;
}
