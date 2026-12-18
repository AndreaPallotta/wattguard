#include "wattguard/actuator.hpp"

#include <systemd/sd-bus.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <system_error>

namespace wattguard {
namespace {

struct BusTarget {
  const char *service;
  const char *path;
};

constexpr std::array<BusTarget, 2> kTargets{{
    {"org.freedesktop.UPower.PowerProfiles", "/org/freedesktop/UPower/PowerProfiles"},
    {"net.hadess.PowerProfiles", "/net/hadess/PowerProfiles"},
}};

struct BusDeleter {
  void operator()(sd_bus *b) const noexcept {
    if (b)
      sd_bus_unref(b);
  }
};

struct BusErr {
  sd_bus_error err{};
  ~BusErr() {
    sd_bus_error_free(&err);
  }
};

struct FreeDeleter {
  void operator()(char *p) const noexcept {
    std::free(p);
  }
};

bool valid_profile(std::string_view p) noexcept {
  return p == "power-saver" || p == "balanced" || p == "performance";
}

class SdBusPowerProfileBackend final : public PowerProfileBackend {
public:
  std::optional<std::string> get_active_profile(std::string &error) override {
    std::unique_ptr<sd_bus, BusDeleter> bus;
    if (!ensure_bus(bus, error))
      return std::nullopt;
    for (const BusTarget &t : kTargets) {
      BusErr be;
      char *raw = nullptr;
      const int rc = sd_bus_get_property_string(bus.get(), t.service, t.path, t.service,
                                                "ActiveProfile", &be.err, &raw);
      std::unique_ptr<char, FreeDeleter> holder(raw);
      if (rc >= 0 && raw)
        return std::string(raw);
      error =
          be.err.message ? be.err.message : std::error_code(-rc, std::generic_category()).message();
    }
    return std::nullopt;
  }

  bool set_active_profile(std::string_view profile, std::string &error) override {
    if (!valid_profile(profile)) {
      error = "invalid power profile";
      return false;
    }
    std::unique_ptr<sd_bus, BusDeleter> bus;
    if (!ensure_bus(bus, error))
      return false;
    const std::string val(profile);
    for (const BusTarget &t : kTargets) {
      BusErr be;
      const int rc = sd_bus_set_property(bus.get(), t.service, t.path, t.service, "ActiveProfile",
                                         &be.err, "s", val.c_str());
      if (rc >= 0)
        return true;
      error =
          be.err.message ? be.err.message : std::error_code(-rc, std::generic_category()).message();
    }
    return false;
  }

private:
  static bool ensure_bus(std::unique_ptr<sd_bus, BusDeleter> &bus, std::string &error) {
    sd_bus *raw = nullptr;
    const int rc = sd_bus_open_system(&raw);
    if (rc < 0 || !raw) {
      error =
          "sd_bus_open_system failed: " + std::error_code(-rc, std::generic_category()).message();
      return false;
    }
    bus.reset(raw);
    return true;
  }
};

} // namespace

ActuatorResult RollbackGuard::rollback_all() {
  ActuatorResult overall{true, {}};
  std::vector<Actuator *> failed;
  try {
    failed.reserve(actuators_.size());
  } catch (...) {
  }
  for (std::size_t i = actuators_.size(); i > 0; --i) {
    Actuator *act = actuators_[i - 1];
    if (act) {
      bool ok = false;
      try {
        const ActuatorResult res = act->rollback();
        ok = res.ok;
        if (!ok) {
          if (!overall.error.empty())
            overall.error += "; ";
          overall.error += std::string(act->name()) + ": " + res.error;
        }
      } catch (...) {
        ok = false;
        try {
          if (!overall.error.empty())
            overall.error += "; ";
          overall.error += std::string(act->name()) + ": exception during rollback";
        } catch (...) {
        }
      }
      if (!ok) {
        overall.ok = false;
        try {
          failed.push_back(act);
        } catch (...) {
        }
      }
    }
  }
  std::reverse(failed.begin(), failed.end());
  actuators_ = std::move(failed);
  released_ = actuators_.empty();
  return overall;
}

std::unique_ptr<PowerProfileBackend> make_sdbus_power_profile_backend() {
  return std::make_unique<SdBusPowerProfileBackend>();
}

PowerProfileActuator::PowerProfileActuator(std::unique_ptr<PowerProfileBackend> backend,
                                           bool dry_run)
    : backend_(std::move(backend)), dry_run_(dry_run) {}

ActuatorResult PowerProfileActuator::apply(const PolicyDecision &decision) {
  if (!valid_profile(decision.power_profile))
    return {false, "invalid target power profile: " + decision.power_profile};
  if (dry_run_) {
    last_applied_profile_ = decision.power_profile;
    return {true, {}};
  }
  if (!backend_)
    return {false, "power profile backend is null"};
  std::string err;
  if (!baseline_profile_) {
    const std::optional<std::string> cur = backend_->get_active_profile(err);
    if (!cur || !valid_profile(*cur))
      return {false, err.empty() ? "invalid or unreadable active power profile" : err};
    baseline_profile_ = *cur;
    last_applied_profile_ = *cur;
  }
  if (last_applied_profile_ == decision.power_profile)
    return {true, {}};
  if (!backend_->set_active_profile(decision.power_profile, err))
    return {false, err.empty() ? "failed setting power profile" : err};
  last_applied_profile_ = decision.power_profile;
  return {true, {}};
}

ActuatorResult PowerProfileActuator::rollback() {
  if (dry_run_ || !baseline_profile_) {
    last_applied_profile_.reset();
    return {true, {}};
  }
  if (!backend_)
    return {false, "power profile backend is null"};
  std::string err;
  if (last_applied_profile_ != baseline_profile_ &&
      !backend_->set_active_profile(*baseline_profile_, err))
    return {false, err.empty() ? "failed restoring power profile" : err};
  baseline_profile_.reset();
  last_applied_profile_.reset();
  return {true, {}};
}

} // namespace wattguard
