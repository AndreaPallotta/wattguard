#pragma once

#include <signal.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "wattguard/fd.hpp"
#include "wattguard/kmod_client.hpp"
#include "wattguard/psi.hpp"

namespace wattguard {

struct PowerUevent {
  std::string action;
  std::string devpath;
  std::string subsystem;
  std::string name;
};

[[nodiscard]] std::optional<PowerUevent> parse_power_supply_uevent(std::string_view payload);

enum class EventSource { Signal, Kmod, Uevent, PsiCpu, PsiMemory, PsiIo, Timer, Ipc };

struct EventLoopConfig {
  std::chrono::milliseconds fallback_interval{1000};
  bool enable_kmod = true;
  bool enable_uevent = true;
  bool enable_psi_triggers = true;
  std::filesystem::path kmod_device = WG_DEVICE_PATH;
  std::filesystem::path psi_root = kDefaultPsiRoot;
  /// Non-owning borrowed fd (must be O_NONBLOCK | O_CLOEXEC and outlive EventLoop); -1 disables.
  int extra_fd = -1;
};

struct ReactorEvent {
  EventSource source = EventSource::Timer;
  std::vector<struct wg_proc_event> proc_events;
  std::optional<PowerUevent> uevent;
};

class SignalMaskGuard {
public:
  SignalMaskGuard() noexcept = default;
  explicit SignalMaskGuard(sigset_t old_mask) noexcept : old_mask_(old_mask), active_(true) {}
  ~SignalMaskGuard() {
    reset();
  }
  SignalMaskGuard(const SignalMaskGuard &) = delete;
  SignalMaskGuard &operator=(const SignalMaskGuard &) = delete;
  SignalMaskGuard(SignalMaskGuard &&other) noexcept
      : old_mask_(other.old_mask_), active_(std::exchange(other.active_, false)) {}
  SignalMaskGuard &operator=(SignalMaskGuard &&other) noexcept {
    if (this != &other) {
      reset();
      old_mask_ = other.old_mask_;
      active_ = std::exchange(other.active_, false);
    }
    return *this;
  }
  void reset() noexcept {
    if (std::exchange(active_, false)) {
      ::pthread_sigmask(SIG_SETMASK, &old_mask_, nullptr);
    }
  }

private:
  sigset_t old_mask_{};
  bool active_ = false;
};

class EventLoop {
public:
  [[nodiscard]] static std::optional<EventLoop> create(const EventLoopConfig &config = {});

  [[nodiscard]] bool degraded_kmod() const noexcept {
    return degraded_kmod_;
  }
  [[nodiscard]] const std::vector<std::string> &warnings() const noexcept {
    return warnings_;
  }
  [[nodiscard]] int run(const std::function<bool(const ReactorEvent &)> &on_event);

private:
  bool handle_event(std::uint64_t tag, const std::function<bool(const ReactorEvent &)> &on_event,
                    bool &stopped_cleanly);

  SignalMaskGuard signal_mask_;
  UniqueFd epoll_fd_;
  UniqueFd signal_fd_;
  UniqueFd timer_fd_;
  UniqueFd uevent_fd_;
  UniqueFd psi_cpu_fd_;
  UniqueFd psi_mem_fd_;
  UniqueFd psi_io_fd_;
  std::optional<KmodClient> kmod_;
  int extra_fd_ = -1;
  bool degraded_kmod_ = false;
  std::vector<std::string> warnings_;
};

} // namespace wattguard
