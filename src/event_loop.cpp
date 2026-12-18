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

} // namespace

std::optional<PowerUevent> parse_power_supply_uevent(std::string_view payload) {
  if (payload.empty()) {
    return std::nullopt;
  }
  PowerUevent parsed;
  for (std::size_t pos = 0; pos < payload.size();) {
    const auto nul = payload.find('\0', pos);
    const std::string_view tok =
        nul == std::string_view::npos ? payload.substr(pos) : payload.substr(pos, nul - pos);
    if (tok.starts_with("ACTION="))
      parsed.action = std::string(tok.substr(7));
    else if (tok.starts_with("DEVPATH="))
      parsed.devpath = std::string(tok.substr(8));
    else if (tok.starts_with("SUBSYSTEM="))
      parsed.subsystem = std::string(tok.substr(10));
    else if (tok.starts_with("POWER_SUPPLY_NAME="))
      parsed.name = std::string(tok.substr(18));
    pos = (nul == std::string_view::npos) ? payload.size() : nul + 1;
  }
  return parsed.subsystem == "power_supply" ? std::optional<PowerUevent>(std::move(parsed))
                                            : std::nullopt;
}

std::optional<EventLoop> EventLoop::create(const EventLoopConfig &config) {
  EventLoop loop;
  loop.epoll_fd_.reset(::epoll_create1(EPOLL_CLOEXEC));
  sigset_t mask{};
  sigset_t old_mask{};
  ::sigemptyset(&mask);
  ::sigaddset(&mask, SIGINT);
  ::sigaddset(&mask, SIGTERM);
  if (!loop.epoll_fd_.valid() || ::sigprocmask(SIG_BLOCK, &mask, &old_mask) != 0) {
    return std::nullopt;
  }
  loop.signal_mask_ = SignalMaskGuard(old_mask);
  loop.signal_fd_.reset(::signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC));
  if (!loop.signal_fd_.valid() ||
      !add_epoll_fd(loop.epoll_fd_.get(), loop.signal_fd_.get(), EPOLLIN, EventSource::Signal)) {
    return std::nullopt;
  }

  const auto ms = std::max(config.fallback_interval, std::chrono::milliseconds{100}).count();
  loop.timer_fd_.reset(::timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC));
  struct itimerspec its{};
  its.it_value.tv_sec = static_cast<time_t>(ms / 1000);
  its.it_value.tv_nsec = static_cast<long>((ms % 1000) * 1'000'000);
  its.it_interval = its.it_value;
  if (!loop.timer_fd_.valid() || ::timerfd_settime(loop.timer_fd_.get(), 0, &its, nullptr) != 0 ||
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
    struct sockaddr_nl addr{};
    addr.nl_family = AF_NETLINK;
    addr.nl_groups = 1;
    if (!loop.uevent_fd_.valid() ||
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
  return loop;
}

bool EventLoop::handle_event(std::uint64_t tag,
                             const std::function<bool(const ReactorEvent &)> &on_event,
                             bool &stopped_cleanly) {
  const auto source = static_cast<EventSource>(tag);
  if (source == EventSource::Signal) {
    struct signalfd_siginfo info{};
    stopped_cleanly =
        ::read(signal_fd_.get(), &info, sizeof(info)) == static_cast<ssize_t>(sizeof(info));
    return !stopped_cleanly;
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
    std::array<char, kMaxUeventBytes> buf{};
    const ssize_t n = ::recv(uevent_fd_.get(), buf.data(), buf.size(), MSG_DONTWAIT);
    ev.uevent =
        n > 0 ? parse_power_supply_uevent(std::string_view(buf.data(), static_cast<std::size_t>(n)))
              : std::nullopt;
    return ev.uevent.has_value() ? on_event(ev) : true;
  }
  return on_event(ev);
}

int EventLoop::run(const std::function<bool(const ReactorEvent &)> &on_event) {
  if (!epoll_fd_.valid()) {
    return 1;
  }
  std::array<struct epoll_event, 16> ready{};
  bool running = true;
  bool stopped_cleanly = false;
  while (running) {
    const int nready =
        ::epoll_wait(epoll_fd_.get(), ready.data(), static_cast<int>(ready.size()), -1);
    if (nready < 0) {
      if (errno != EINTR) {
        return 1;
      }
    } else {
      for (int i = 0; i < nready && running; ++i) {
        running =
            handle_event(ready[static_cast<std::size_t>(i)].data.u64, on_event, stopped_cleanly);
      }
    }
  }
  return (stopped_cleanly || !running) ? 0 : 1;
}

} // namespace wattguard
