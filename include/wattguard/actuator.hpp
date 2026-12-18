#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "wattguard/policy.hpp"

namespace wattguard {

struct ActuatorResult {
  bool ok = false;
  std::string error;
};

class Actuator {
public:
  virtual ~Actuator() = default;
  [[nodiscard]] virtual std::string_view name() const noexcept = 0;
  [[nodiscard]] virtual ActuatorResult apply(const PolicyDecision &decision) = 0;
  [[nodiscard]] virtual ActuatorResult rollback() = 0;

protected:
  Actuator() = default;
  Actuator(const Actuator &) = delete;
  Actuator &operator=(const Actuator &) = delete;
  Actuator(Actuator &&) = delete;
  Actuator &operator=(Actuator &&) = delete;
};

class RollbackGuard {
public:
  RollbackGuard() = default;
  RollbackGuard(const RollbackGuard &) = delete;
  RollbackGuard &operator=(const RollbackGuard &) = delete;
  RollbackGuard(RollbackGuard &&other) noexcept
      : actuators_(std::move(other.actuators_)), released_(other.released_) {
    other.released_ = true;
  }
  RollbackGuard &operator=(RollbackGuard &&other) noexcept {
    if (this != &other) {
      if (!released_) {
        try {
          (void)rollback_all();
        } catch (...) {
        }
      }
      actuators_ = std::move(other.actuators_);
      released_ = other.released_;
      other.released_ = true;
    }
    return *this;
  }
  ~RollbackGuard() noexcept {
    if (!released_) {
      try {
        (void)rollback_all();
      } catch (...) {
      }
    }
  }

  /// Registers a non-owning reference; `actuator` must outlive this guard unless released.
  void add(Actuator &actuator) {
    for (Actuator *existing : actuators_) {
      if (existing == &actuator)
        return;
    }
    actuators_.push_back(&actuator);
    released_ = false;
  }
  void release() noexcept {
    actuators_.clear();
    released_ = true;
  }
  /// Rolls back registered actuators in reverse order; clears succeeded entries and sets released_.
  [[nodiscard]] ActuatorResult rollback_all();

private:
  std::vector<Actuator *> actuators_;
  bool released_ = true;
};

class PowerProfileBackend {
public:
  virtual ~PowerProfileBackend() = default;
  [[nodiscard]] virtual std::optional<std::string> get_active_profile(std::string &error) = 0;
  [[nodiscard]] virtual bool set_active_profile(std::string_view profile, std::string &error) = 0;
};

[[nodiscard]] std::unique_ptr<PowerProfileBackend> make_sdbus_power_profile_backend();

class PowerProfileActuator final : public Actuator {
public:
  explicit PowerProfileActuator(std::unique_ptr<PowerProfileBackend> backend, bool dry_run = false);

  [[nodiscard]] std::string_view name() const noexcept override {
    return "power-profile";
  }
  [[nodiscard]] ActuatorResult apply(const PolicyDecision &decision) override;
  [[nodiscard]] ActuatorResult rollback() override;
  [[nodiscard]] const std::optional<std::string> &baseline_profile() const noexcept {
    return baseline_profile_;
  }
  [[nodiscard]] const std::optional<std::string> &last_applied_profile() const noexcept {
    return last_applied_profile_;
  }

private:
  std::unique_ptr<PowerProfileBackend> backend_;
  bool dry_run_ = false;
  std::optional<std::string> baseline_profile_;
  std::optional<std::string> last_applied_profile_;
};

class CgroupActuator final : public Actuator {
public:
  struct SavedValue {
    std::filesystem::path rel_file;
    std::string baseline;
  };

  explicit CgroupActuator(std::filesystem::path cgroup_root = "/sys/fs/cgroup",
                          bool dry_run = false);

  [[nodiscard]] std::string_view name() const noexcept override {
    return "cgroup-v2";
  }
  [[nodiscard]] ActuatorResult apply(const PolicyDecision &decision) override;
  [[nodiscard]] ActuatorResult rollback() override;
  [[nodiscard]] const std::vector<SavedValue> &saved_baselines() const noexcept {
    return baselines_;
  }

private:
  std::filesystem::path cgroup_root_;
  bool dry_run_ = false;
  std::vector<SavedValue> baselines_;
};

} // namespace wattguard
