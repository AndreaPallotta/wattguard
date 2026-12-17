#include "wattguard/power.hpp"

#include <unistd.h>

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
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

bool approx_equal(double lhs, double rhs, double eps = 1e-9) {
  return std::fabs(lhs - rhs) < eps;
}

class TempDir {
public:
  TempDir() {
    static int counter = 0;
    const auto base = std::filesystem::temp_directory_path();
    path_ = base /
            ("wattguard_power_test_" + std::to_string(getpid()) + "_" + std::to_string(counter++));
    std::filesystem::create_directories(path_);
  }

  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }

  TempDir(const TempDir &) = delete;
  TempDir &operator=(const TempDir &) = delete;

  const std::filesystem::path &path() const noexcept {
    return path_;
  }

  std::filesystem::path make_supply(std::string_view name) const {
    const auto dir = path_ / name;
    std::filesystem::create_directories(dir);
    return dir;
  }

private:
  std::filesystem::path path_;
};

void write_attr(const std::filesystem::path &dir, std::string_view attr, std::string_view value) {
  std::ofstream out(dir / attr, std::ios::binary);
  out << value;
}

void test_ac_online_and_charging_power_now() {
  TempDir root;
  const auto ac = root.make_supply("ADP0");
  write_attr(ac, "type", "Mains\n");
  write_attr(ac, "online", "1\n");

  const auto bat = root.make_supply("BAT0");
  write_attr(bat, "type", "Battery\n");
  write_attr(bat, "status", "Charging\n");
  write_attr(bat, "capacity", "82\n");
  write_attr(bat, "power_now", "15250000\n");

  const auto snap = wattguard::read_power_snapshot(root.path());
  WG_CHECK(snap.ac_online.has_value() && *snap.ac_online);
  WG_CHECK(snap.ac_adapters.size() == 1);
  WG_CHECK(snap.ac_adapters[0].name == "ADP0");
  WG_CHECK(snap.ac_adapters[0].online.has_value() && *snap.ac_adapters[0].online);

  WG_CHECK(snap.batteries.size() == 1);
  WG_CHECK(snap.batteries[0].name == "BAT0");
  WG_CHECK(snap.batteries[0].status == wattguard::BatteryStatus::Charging);
  WG_CHECK(snap.batteries[0].capacity_percent.has_value() &&
           *snap.batteries[0].capacity_percent == 82);
  WG_CHECK(snap.batteries[0].power_watts.has_value() &&
           approx_equal(*snap.batteries[0].power_watts, 15.25));
}

void test_discharging_with_power_now() {
  TempDir root;
  const auto ac = root.make_supply("ADP0");
  write_attr(ac, "type", "Mains\n");
  write_attr(ac, "online", "0\n");

  const auto bat = root.make_supply("BAT0");
  write_attr(bat, "type", "Battery\n");
  write_attr(bat, "status", "Discharging\n");
  write_attr(bat, "capacity", "67\n");
  write_attr(bat, "power_now", "12500000\n");

  const auto snap = wattguard::read_power_snapshot(root.path());
  WG_CHECK(snap.ac_online.has_value() && !*snap.ac_online);
  WG_CHECK(snap.batteries.size() == 1);
  WG_CHECK(snap.batteries[0].status == wattguard::BatteryStatus::Discharging);
  WG_CHECK(snap.batteries[0].capacity_percent.has_value() &&
           *snap.batteries[0].capacity_percent == 67);
  WG_CHECK(snap.batteries[0].power_watts.has_value() &&
           approx_equal(*snap.batteries[0].power_watts, 12.5));
}

void test_current_voltage_fallback() {
  TempDir root;
  {
    const auto bat = root.make_supply("BAT0");
    write_attr(bat, "type", "Battery\n");
    write_attr(bat, "status", "Discharging\n");
    write_attr(bat, "capacity", "50\n");
    write_attr(bat, "current_now", "2000000\n");
    write_attr(bat, "voltage_now", "11500000\n");
  }
  {
    const auto bat = root.make_supply("BAT1");
    write_attr(bat, "type", "Battery\n");
    write_attr(bat, "status", "Discharging\n");
    write_attr(bat, "current_now", "-1500000\n");
    write_attr(bat, "voltage_now", "12000000\n");
  }
  {
    const auto bat = root.make_supply("BAT2");
    write_attr(bat, "type", "Battery\n");
    write_attr(bat, "power_now", "bad\n");
    write_attr(bat, "current_now", "1000000\n");
    write_attr(bat, "voltage_now", "10000000\n");
  }
  {
    const auto bat = root.make_supply("BAT3");
    write_attr(bat, "type", "Battery\n");
    write_attr(bat, "power_now", "-100\n");
    write_attr(bat, "current_now", "1000000\n");
    write_attr(bat, "voltage_now", "11000000\n");
  }
  {
    const auto bat = root.make_supply("BAT4");
    write_attr(bat, "type", "Battery\n");
    write_attr(bat, "current_now", "1000000\n");
    write_attr(bat, "voltage_now", "-12000000\n");
  }
  {
    const auto bat = root.make_supply("BAT5");
    write_attr(bat, "type", "Battery\n");
    write_attr(bat, "current_now", "1000000\n");
  }

  const auto snap = wattguard::read_power_snapshot(root.path());
  WG_CHECK(snap.batteries.size() == 6);
  WG_CHECK(snap.batteries[0].power_watts.has_value() &&
           approx_equal(*snap.batteries[0].power_watts, 23.0));
  WG_CHECK(snap.batteries[1].power_watts.has_value() &&
           approx_equal(*snap.batteries[1].power_watts, 18.0));
  WG_CHECK(snap.batteries[2].power_watts.has_value() &&
           approx_equal(*snap.batteries[2].power_watts, 10.0));
  WG_CHECK(snap.batteries[3].power_watts.has_value() &&
           approx_equal(*snap.batteries[3].power_watts, 11.0));
  WG_CHECK(!snap.batteries[4].power_watts.has_value());
  WG_CHECK(!snap.batteries[5].power_watts.has_value());
}

void test_status_variants_and_helpers() {
  using wattguard::BatteryStatus;
  WG_CHECK(wattguard::to_string(BatteryStatus::Charging) == "Charging");
  WG_CHECK(wattguard::to_string(BatteryStatus::Discharging) == "Discharging");
  WG_CHECK(wattguard::to_string(BatteryStatus::Full) == "Full");
  WG_CHECK(wattguard::to_string(BatteryStatus::NotCharging) == "Not charging");
  WG_CHECK(wattguard::to_string(BatteryStatus::Unknown) == "Unknown");

  WG_CHECK(wattguard::parse_battery_status("Charging") == BatteryStatus::Charging);
  WG_CHECK(wattguard::parse_battery_status("Discharging") == BatteryStatus::Discharging);
  WG_CHECK(wattguard::parse_battery_status("Full") == BatteryStatus::Full);
  WG_CHECK(wattguard::parse_battery_status("Not charging") == BatteryStatus::NotCharging);
  WG_CHECK(wattguard::parse_battery_status("Unknown") == BatteryStatus::Unknown);
  WG_CHECK(wattguard::parse_battery_status("Bogus") == BatteryStatus::Unknown);

  TempDir root;
  const auto full_bat = root.make_supply("BAT0");
  write_attr(full_bat, "type", "Battery");
  write_attr(full_bat, "status", "Full");
  write_attr(full_bat, "power_now", "0");

  const auto not_chg = root.make_supply("BAT1");
  write_attr(not_chg, "type", "Battery");
  write_attr(not_chg, "status", "Not charging");

  const auto missing_status = root.make_supply("BAT2");
  write_attr(missing_status, "type", "Battery");

  const auto bogus_status = root.make_supply("BAT3");
  write_attr(bogus_status, "type", "Battery");
  write_attr(bogus_status, "status", "InvalidState");

  const auto snap = wattguard::read_power_snapshot(root.path());
  WG_CHECK(snap.batteries.size() == 4);
  WG_CHECK(snap.batteries[0].status == BatteryStatus::Full);
  WG_CHECK(snap.batteries[0].power_watts.has_value() &&
           approx_equal(*snap.batteries[0].power_watts, 0.0));
  WG_CHECK(snap.batteries[1].status == BatteryStatus::NotCharging);
  WG_CHECK(snap.batteries[2].status == BatteryStatus::Unknown);
  WG_CHECK(snap.batteries[3].status == BatteryStatus::Unknown);
}

void test_boundaries_and_malformed_inputs() {
  TempDir root;
  const auto zero_cap = root.make_supply("BAT0");
  write_attr(zero_cap, "type", "  Battery\r\n");
  write_attr(zero_cap, "capacity", " 0 \n");

  const auto full_cap = root.make_supply("BAT1");
  write_attr(full_cap, "type", "Battery");
  write_attr(full_cap, "capacity", "100");

  const auto neg_cap = root.make_supply("BAT2");
  write_attr(neg_cap, "type", "Battery");
  write_attr(neg_cap, "capacity", "-1");

  const auto over_cap = root.make_supply("BAT3");
  write_attr(over_cap, "type", "Battery");
  write_attr(over_cap, "capacity", "101");

  const auto partial_cap = root.make_supply("BAT4");
  write_attr(partial_cap, "type", "Battery");
  write_attr(partial_cap, "capacity", "50abc");

  const auto empty_cap = root.make_supply("BAT5");
  write_attr(empty_cap, "type", "Battery");
  write_attr(empty_cap, "capacity", "   \n");

  const auto ac_bad_num = root.make_supply("ADP0");
  write_attr(ac_bad_num, "type", "  Mains\r\n");
  write_attr(ac_bad_num, "online", "2");

  const auto ac_bad_str = root.make_supply("ADP1");
  write_attr(ac_bad_str, "type", "Mains");
  write_attr(ac_bad_str, "online", "yes");

  const auto ac_missing = root.make_supply("ADP2");
  write_attr(ac_missing, "type", "Mains");

  const auto snap = wattguard::read_power_snapshot(root.path());
  WG_CHECK(!snap.ac_online.has_value());
  WG_CHECK(snap.ac_adapters.size() == 3);
  WG_CHECK(!snap.ac_adapters[0].online.has_value());
  WG_CHECK(!snap.ac_adapters[1].online.has_value());
  WG_CHECK(!snap.ac_adapters[2].online.has_value());

  WG_CHECK(snap.batteries.size() == 6);
  WG_CHECK(snap.batteries[0].capacity_percent.has_value() &&
           *snap.batteries[0].capacity_percent == 0);
  WG_CHECK(snap.batteries[1].capacity_percent.has_value() &&
           *snap.batteries[1].capacity_percent == 100);
  WG_CHECK(!snap.batteries[2].capacity_percent.has_value());
  WG_CHECK(!snap.batteries[3].capacity_percent.has_value());
  WG_CHECK(!snap.batteries[4].capacity_percent.has_value());
  WG_CHECK(!snap.batteries[5].capacity_percent.has_value());
}

void test_multi_adapter_sorting_and_filtering() {
  TempDir root;
  const auto ac1 = root.make_supply("ADP1");
  write_attr(ac1, "type", "Mains");
  write_attr(ac1, "online", "1");

  const auto ac0 = root.make_supply("ADP0");
  write_attr(ac0, "type", "Mains");
  write_attr(ac0, "online", "0");

  const auto usb = root.make_supply("ucsi-source-psy-USBC000:001");
  write_attr(usb, "type", "USB");
  write_attr(usb, "online", "1");

  const auto bat1 = root.make_supply("BAT1");
  write_attr(bat1, "type", "Battery");

  const auto bat0 = root.make_supply("BAT0");
  write_attr(bat0, "type", "Battery");

  const auto no_type = root.make_supply("MISC0");
  write_attr(no_type, "online", "1");

  write_attr(root.path(), "not_a_directory", "ignored");

  const auto snap = wattguard::read_power_snapshot(root.path());
  WG_CHECK(snap.ac_online.has_value() && *snap.ac_online);
  WG_CHECK(snap.ac_adapters.size() == 2);
  WG_CHECK(snap.ac_adapters[0].name == "ADP0");
  WG_CHECK(snap.ac_adapters[1].name == "ADP1");
  WG_CHECK(snap.batteries.size() == 2);
  WG_CHECK(snap.batteries[0].name == "BAT0");
  WG_CHECK(snap.batteries[1].name == "BAT1");
}

void test_nonexistent_root() {
  const auto snap =
      wattguard::read_power_snapshot("/tmp/wattguard_definitely_missing_sysfs_root_987654");
  WG_CHECK(!snap.ac_online.has_value());
  WG_CHECK(snap.ac_adapters.empty());
  WG_CHECK(snap.batteries.empty());
}

} // namespace

int main() {
  test_ac_online_and_charging_power_now();
  test_discharging_with_power_now();
  test_current_voltage_fallback();
  test_status_variants_and_helpers();
  test_boundaries_and_malformed_inputs();
  test_multi_adapter_sorting_and_filtering();
  test_nonexistent_root();

  if (g_failures > 0) {
    std::cerr << g_failures << " check(s) failed\n";
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
