#include "wattguard/event_loop.hpp"

#include <fcntl.h>
#include <linux/netlink.h>
#include <sys/epoll.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <utility>

namespace wattguard {
namespace {

constexpr std::size_t kMaxUeventBytes = 4096;
constexpr std::string_view kPsiTriggerSpec = "some 200000 2000000";

bool add_epoll_fd(int epoll_fd, int fd, std::uint32_t events, EventSource source) noexcept {
  struct epoll_event ev{};
  ev.events = events;
  ev.data.u64 = static_cast<std::uint64_t>(source);
  return ::epoll_ctl(epoll_fd, EPOLL_CTL_ADD, fd, &ev) == 0;
}

UniqueFd try_arm_psi(int epoll_fd, const std::filesystem::path &path, EventSource src) noexcept {
  UniqueFd fd(::open(path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC));
  if (!fd.valid() ||
      ::write(fd.get(), kPsiTriggerSpec.data(), kPsiTriggerSpec.size()) !=
          static_cast<ssize_t>(kPsiTriggerSpec.size()) ||
      !add_epoll_fd(epoll_fd, fd.get(), EPOLLPRI, src)) {
    return {};
  }
  return fd;
}

constexpr std::size_t align_cmsg(std::size_t n) noexcept {
  constexpr std::size_t kAlign = sizeof(std::size_t);
  return (n + kAlign - 1U) & ~(kAlign - 1U);
}
constexpr std::size_t kUcredCmsgLen = align_cmsg(sizeof(struct cmsghdr)) + sizeof(struct ucred);
constexpr std::size_t kUcredCmsgSpace =
    align_cmsg(sizeof(struct cmsghdr)) + align_cmsg(sizeof(struct ucred));

std::optional<PowerUevent> recv_kernel_power_uevent(int sock_fd) {
  struct sockaddr_nl src_addr{};
  std::array<char, kMaxUeventBytes> buf{};
  struct iovec iov{buf.data(), buf.size()};
  alignas(struct cmsghdr) std::array<char, kUcredCmsgSpace> ctrl{};
  struct msghdr msg{&src_addr, sizeof(src_addr), &iov, 1, ctrl.data(), ctrl.size(), 0};

  const ssize_t n = ::recvmsg(sock_fd, &msg, MSG_DONTWAIT);
  if (n <= 0 || src_addr.nl_family != AF_NETLINK || src_addr.nl_pid != 0U ||
      (msg.msg_flags & MSG_TRUNC) != 0) {
    return std::nullopt;
  }
  bool kernel_root_cred = false;
  for (struct cmsghdr *c = CMSG_FIRSTHDR(&msg); c != nullptr; c = CMSG_NXTHDR(&msg, c)) {
    if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_CREDENTIALS &&
        c->cmsg_len >= kUcredCmsgLen) {
      struct ucred cred{};
      std::memcpy(&cred, CMSG_DATA(c), sizeof(cred));
      kernel_root_cred = (cred.uid == 0U);
    }
  }
  return kernel_root_cred
             ? parse_power_supply_uevent(std::string_view(buf.data(), static_cast<std::size_t>(n)))
             : std::nullopt;
}

} // namespace

std::optional<PowerUevent> parse_power_supply_uevent(std::string_view payload) {
  if (payload.empty())
    return std::nullopt;
  PowerUevent p;
  for (std::size_t pos = 0; pos < payload.size();) {
    const auto nul = payload.find('\0', pos);
    const auto tok =
        nul == std::string_view::npos ? payload.substr(pos) : payload.substr(pos, nul - pos);
    if (tok.starts_with("ACTION="))
      p.action = std::string(tok.substr(7));
    else if (tok.starts_with("DEVPATH="))
      p.devpath = std::string(tok.substr(8));
    else if (tok.starts_with("SUBSYSTEM="))
      p.subsystem = std::string(tok.substr(10));
    else if (tok.starts_with("POWER_SUPPLY_NAME="))
      p.name = std::string(tok.substr(18));
    pos = (nul == std::string_view::npos) ? payload.size() : nul + 1;
  }
  return p.subsystem == "power_supply" ? std::optional<PowerUevent>(std::move(p)) : std::nullopt;
}

std::optional<EventLoop> EventLoop::create(const EventLoopConfig &config) {
  EventLoop loop;
  loop.epoll_fd_.reset(::epoll_create1(EPOLL_CLOEXEC));
  sigset_t mask{};
  sigset_t old_mask{};
  ::sigemptyset(&mask);
  ::sigaddset(&mask, SIGINT);
  ::sigaddset(&mask, SIGTERM);
  if (!loop.epoll_fd_.valid() || ::pthread_sigmask(SIG_BLOCK, &mask, &old_mask) != 0) {
    return std::nullopt;
  }
  loop.signal_mask_ = SignalMaskGuard(old_mask);
  loop.signal_fd_.reset(::signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC));
  const auto ms = std::max(config.fallback_interval, std::chrono::milliseconds{100}).count();
  loop.timer_fd_.reset(::timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC));
  struct itimerspec its{};
  its.it_value.tv_sec = static_cast<time_t>(ms / 1000);
  its.it_value.tv_nsec = static_cast<long>((ms % 1000) * 1'000'000);
  its.it_interval = its.it_value;
  if (!loop.signal_fd_.valid() || !loop.timer_fd_.valid() ||
      ::timerfd_settime(loop.timer_fd_.get(), 0, &its, nullptr) != 0 ||
      !add_epoll_fd(loop.epoll_fd_.get(), loop.signal_fd_.get(), EPOLLIN, EventSource::Signal) ||
      !add_epoll_fd(loop.epoll_fd_.get(), loop.timer_fd_.get(), EPOLLIN, EventSource::Timer)) {
    return std::nullopt;
  }

  if (config.enable_kmod) {
    loop.kmod_ = KmodClient::open_device(config.kmod_device);
    if (!loop.kmod_.has_value() ||
        !add_epoll_fd(loop.epoll_fd_.get(), loop.kmod_->fd(), EPOLLIN, EventSource::Kmod)) {
      loop.kmod_.reset();
      loop.degraded_kmod_ = true;
      loop.warnings_.push_back(
          "warning: /dev/wattguard unavailable; running in degraded /proc fallback mode");
    }
  }
  if (config.enable_uevent) {
    loop.uevent_fd_.reset(
        ::socket(AF_NETLINK, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, NETLINK_KOBJECT_UEVENT));
    const int passcred = 1;
    struct sockaddr_nl addr{};
    addr.nl_family = AF_NETLINK;
    addr.nl_groups = 1;
    if (!loop.uevent_fd_.valid() ||
        ::setsockopt(loop.uevent_fd_.get(), SOL_SOCKET, SO_PASSCRED, &passcred, sizeof(passcred)) !=
            0 ||
        ::bind(loop.uevent_fd_.get(), reinterpret_cast<const struct sockaddr *>(&addr),
               sizeof(addr)) != 0 ||
        !add_epoll_fd(loop.epoll_fd_.get(), loop.uevent_fd_.get(), EPOLLIN, EventSource::Uevent)) {
      loop.uevent_fd_.reset();
      loop.warnings_.push_back(
          "warning: netlink power_supply uevent socket unavailable; relying on timer polling");
    }
  }
  if (config.enable_psi_triggers) {
    loop.psi_cpu_fd_ =
        try_arm_psi(loop.epoll_fd_.get(), config.psi_root / "cpu", EventSource::PsiCpu);
    loop.psi_mem_fd_ =
        try_arm_psi(loop.epoll_fd_.get(), config.psi_root / "memory", EventSource::PsiMemory);
    loop.psi_io_fd_ = try_arm_psi(loop.epoll_fd_.get(), config.psi_root / "io", EventSource::PsiIo);
  }
  if (config.extra_fd >= 0) {
    const int fl = ::fcntl(config.extra_fd, F_GETFL, 0);
    const int fd_fl = ::fcntl(config.extra_fd, F_GETFD, 0);
    if (fl < 0 || fd_fl < 0 || (fl & O_NONBLOCK) == 0 || (fd_fl & FD_CLOEXEC) == 0 ||
        !add_epoll_fd(loop.epoll_fd_.get(), config.extra_fd, EPOLLIN, EventSource::Ipc)) {
      return std::nullopt;
    }
    loop.extra_fd_ = config.extra_fd;
  }
  return loop;
}

bool EventLoop::handle_event(std::uint64_t tag,
                             const std::function<bool(const ReactorEvent &)> &on_event,
                             bool &fatal_error) {
  const auto source = static_cast<EventSource>(tag);
  if (source == EventSource::Signal) {
    struct signalfd_siginfo info{};
    const ssize_t n = ::read(signal_fd_.get(), &info, sizeof(info));
    if (n == static_cast<ssize_t>(sizeof(info)))
      return false;
    if (n < 0 && (errno == EAGAIN || errno == EINTR))
      return true;
    fatal_error = true;
    return false;
  }
  ReactorEvent ev;
  ev.source = source;
  if (source == EventSource::Timer) {
    std::uint64_t exp = 0;
    while (::read(timer_fd_.get(), &exp, sizeof(exp)) < 0 && errno == EINTR) {
    }
    return on_event(ev);
  }
  if (source == EventSource::Kmod) {
    ev.proc_events =
        kmod_.has_value() ? kmod_->drain_events() : std::vector<struct wg_proc_event>{};
    return ev.proc_events.empty() ? true : on_event(ev);
  }
  if (source == EventSource::Uevent) {
    ev.uevent = recv_kernel_power_uevent(uevent_fd_.get());
    return ev.uevent.has_value() ? on_event(ev) : true;
  }
  return on_event(ev);
}

int EventLoop::run(const std::function<bool(const ReactorEvent &)> &on_event) {
  if (!epoll_fd_.valid())
    return 1;
  std::array<struct epoll_event, 16> ready{};
  bool running = true;
  bool fatal_error = false;
  while (running) {
    const int nready =
        ::epoll_wait(epoll_fd_.get(), ready.data(), static_cast<int>(ready.size()), -1);
    if (nready < 0) {
      if (errno != EINTR)
        return 1;
    } else {
      for (int i = 0; i < nready && running; ++i) {
        const auto &ev = ready[static_cast<std::size_t>(i)];
        const bool is_ipc = static_cast<EventSource>(ev.data.u64) == EventSource::Ipc;
        if (!is_ipc || (ev.events & EPOLLIN) != 0)
          running = handle_event(ev.data.u64, on_event, fatal_error);
        if (running && is_ipc && (ev.events & (EPOLLERR | EPOLLHUP)) != 0 && extra_fd_ >= 0) {
          (void)::epoll_ctl(epoll_fd_.get(), EPOLL_CTL_DEL, extra_fd_, nullptr);
          extra_fd_ = -1;
        }
      }
    }
  }
  return fatal_error ? 1 : 0;
}

} // namespace wattguard
