#include "wattguard/kmod_uapi.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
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

void drain_nonblock(int fd) {
  struct wg_proc_event ev{};
  bool empty = false;
  while (!empty) {
    errno = 0;
    const ssize_t n = ::read(fd, &ev, sizeof(ev));
    if (n < 0) {
      WG_CHECK(errno == EAGAIN);
      empty = true;
    }
  }
}

pid_t spawn_true(unsigned int delay_us) {
  const pid_t pid = ::fork();
  if (pid == 0) {
    if (delay_us > 0U) {
      ::usleep(delay_us);
    }
    ::execl("/bin/true", "true", static_cast<char *>(nullptr));
    ::_exit(127);
  }
  return pid;
}

bool wait_child_ok(pid_t pid) {
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0) {
    if (errno != EINTR) {
      return false;
    }
  }
  return status == 0;
}

} // namespace

int main() {
  const ScopedFd fd(::open(WG_DEVICE_PATH, O_RDONLY | O_NONBLOCK | O_CLOEXEC));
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

  // Null user pointer returns -EFAULT
  errno = 0;
  WG_CHECK(::syscall(SYS_read, fd.get(), static_cast<void *>(nullptr),
                     sizeof(struct wg_proc_event)) == -1 &&
           errno == EFAULT);

  // Verify ioctl stats & reset
  struct wg_kmod_stats stats{};
  WG_CHECK(::ioctl(fd.get(), WG_IOC_GET_STATS, &stats) == 0);
  WG_CHECK(stats.abi_version == WG_KMOD_ABI_VERSION);
  WG_CHECK(stats.active_opens >= 1U);
  WG_CHECK(stats.total_opens >= 1U);

  errno = 0;
  WG_CHECK(::syscall(SYS_ioctl, fd.get(), static_cast<unsigned long>(WG_IOC_GET_STATS),
                     static_cast<void *>(nullptr)) == -1 &&
           errno == EFAULT);

  WG_CHECK(::ioctl(fd.get(), WG_IOC_RESET_STATS) == 0);
  constexpr unsigned long kInvalidIoctl = (static_cast<unsigned long>(WG_IOC_MAGIC) << 8U) | 99U;
  errno = 0;
  WG_CHECK(::ioctl(fd.get(), kInvalidIoctl) == -1 && errno == ENOTTY);

  // Drain any queued events and confirm O_NONBLOCK returns -EAGAIN when empty
  drain_nonblock(fd.get());

  // Spawn /bin/true and capture both EXEC and EXIT via poll() + read()
  const pid_t child_pid = spawn_true(0U);
  WG_CHECK(child_pid > 0);

  bool saw_exec = false;
  bool saw_exit = false;
  for (int iter = 0; iter < 128 && (!saw_exec || !saw_exit); ++iter) {
    struct pollfd pfd{};
    pfd.fd = fd.get();
    pfd.events = POLLIN;
    const int prc = ::poll(&pfd, 1, 3000);
    WG_CHECK(prc > 0);
    if (prc > 0 && (pfd.revents & POLLIN) != 0) {
      struct wg_proc_event ev{};
      bool drained = false;
      while (!drained && (!saw_exec || !saw_exit)) {
        const ssize_t nread = ::read(fd.get(), &ev, sizeof(ev));
        if (nread == static_cast<ssize_t>(sizeof(ev))) {
          WG_CHECK(ev.timestamp_ns > 0U);
          WG_CHECK(ev.reserved == 0U);
          const std::size_t comm_len = ::strnlen(ev.comm, sizeof(ev.comm));
          WG_CHECK(comm_len > 0U && comm_len < sizeof(ev.comm));
          if (ev.pid == static_cast<std::uint32_t>(child_pid)) {
            if (ev.event_type == WG_EVENT_EXEC) {
              WG_CHECK(std::string_view(ev.comm) == "true");
              saw_exec = true;
            } else if (ev.event_type == WG_EVENT_EXIT) {
              saw_exit = true;
            }
          }
        } else {
          drained = true;
        }
      }
    }
  }
  WG_CHECK(wait_child_ok(child_pid));
  WG_CHECK(saw_exec);
  WG_CHECK(saw_exit);

  // Verify blocking read() wakes up when a new event arrives
  drain_nonblock(fd.get());
  const ScopedFd block_fd(::open(WG_DEVICE_PATH, O_RDONLY | O_CLOEXEC));
  WG_CHECK(block_fd.get() >= 0);
  if (block_fd.get() >= 0) {
    const pid_t delayed_pid = spawn_true(50000U);
    WG_CHECK(delayed_pid > 0);
    struct wg_proc_event blk_ev{};
    const ssize_t blk_n = ::read(block_fd.get(), &blk_ev, sizeof(blk_ev));
    WG_CHECK(blk_n == static_cast<ssize_t>(sizeof(blk_ev)));
    WG_CHECK(blk_ev.timestamp_ns > 0U);
    WG_CHECK(wait_child_ok(delayed_pid));
  }

  // Verify stats reflect emitted events and reads
  struct wg_kmod_stats post_stats{};
  WG_CHECK(::ioctl(fd.get(), WG_IOC_GET_STATS, &post_stats) == 0);
  WG_CHECK(post_stats.events_emitted >= 2U);
  WG_CHECK(post_stats.total_reads >= 2U);

  if (g_failures > 0) {
    std::cerr << g_failures << " check(s) failed\n";
    return EXIT_FAILURE;
  }
  std::cout << "kmod_smoke_test passed (child_pid=" << child_pid
            << ", emitted=" << post_stats.events_emitted << ", reads=" << post_stats.total_reads
            << ")\n";
  return EXIT_SUCCESS;
}
