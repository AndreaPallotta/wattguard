#include "wattguard/thermal.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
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
    path_ = base / ("wattguard_thermal_test_" + std::to_string(getpid()) + "_" +
                    std::to_string(counter++));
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

  std::filesystem::path make_subdir(std::string_view name) const {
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

void test_helpers() {
  WG_CHECK(wattguard::to_string(wattguard::ThermalSource::Hwmon) == "hwmon");
  WG_CHECK(wattguard::to_string(wattguard::ThermalSource::ThermalZone) == "thermal_zone");
  WG_CHECK(approx_equal(wattguard::millidegrees_to_celsius(43875), 43.875));
  WG_CHECK(approx_equal(wattguard::millidegrees_to_celsius(0), 0.0));
  WG_CHECK(approx_equal(wattguard::millidegrees_to_celsius(-12500), -12.5));
}

void test_hwmon_k10temp_nvme_and_fallback() {
  TempDir hwmon;
  TempDir thermal;

  const auto k10 = hwmon.make_subdir("hwmon6");
  write_attr(k10, "name", "k10temp\n");
  write_attr(k10, "temp1_label", "Tctl\n");
  write_attr(k10, "temp1_input", "43875\n");

  const auto nvme = hwmon.make_subdir("hwmon4");
  write_attr(nvme, "name", "nvme\n");
  write_attr(nvme, "temp1_label", "Composite\n");
  write_attr(nvme, "temp1_input", "31850\n");
  write_attr(nvme, "temp2_label", "Sensor 1\n");
  write_attr(nvme, "temp2_input", "32100\n");

  const auto acpi = hwmon.make_subdir("hwmon1");
  write_attr(acpi, "name", "acpitz\n");
  write_attr(acpi, "temp1_input", "39000\n");

  const auto sensorless = hwmon.make_subdir("hwmon0");
  write_attr(sensorless, "name", "ADP0\n");

  const auto unnamed = hwmon.make_subdir("hwmon9");
  write_attr(unnamed, "temp1_input", "25000\n");

  const auto snap = wattguard::read_thermal_snapshot(hwmon.path(), thermal.path());
  WG_CHECK(snap.sensors.size() == 5);

  // Sorted by (source, device, channel, label):
  // acpitz, hwmon9, k10temp, nvme/temp1, nvme/temp2
  WG_CHECK(snap.sensors[0].source == wattguard::ThermalSource::Hwmon);
  WG_CHECK(snap.sensors[0].device == "acpitz");
  WG_CHECK(!snap.sensors[0].label.has_value());
  WG_CHECK(snap.sensors[0].channel == "temp1");
  WG_CHECK(approx_equal(snap.sensors[0].temperature_c, 39.0));

  WG_CHECK(snap.sensors[1].device == "hwmon9");
  WG_CHECK(snap.sensors[1].channel == "temp1");
  WG_CHECK(approx_equal(snap.sensors[1].temperature_c, 25.0));

  WG_CHECK(snap.sensors[2].device == "k10temp");
  WG_CHECK(snap.sensors[2].label.has_value() && *snap.sensors[2].label == "Tctl");
  WG_CHECK(snap.sensors[2].channel == "temp1");
  WG_CHECK(approx_equal(snap.sensors[2].temperature_c, 43.875));

  WG_CHECK(snap.sensors[3].device == "nvme");
  WG_CHECK(snap.sensors[3].label.has_value() && *snap.sensors[3].label == "Composite");
  WG_CHECK(snap.sensors[3].channel == "temp1");
  WG_CHECK(approx_equal(snap.sensors[3].temperature_c, 31.85));

  WG_CHECK(snap.sensors[4].device == "nvme");
  WG_CHECK(snap.sensors[4].label.has_value() && *snap.sensors[4].label == "Sensor 1");
  WG_CHECK(snap.sensors[4].channel == "temp2");
  WG_CHECK(approx_equal(snap.sensors[4].temperature_c, 32.1));
}

void test_thermal_zone_and_cooling_device_filtering() {
  TempDir hwmon;
  TempDir thermal;

  const auto tz0 = thermal.make_subdir("thermal_zone0");
  write_attr(tz0, "type", "acpitz\n");
  write_attr(tz0, "temp", "39000\n");

  const auto tz1 = thermal.make_subdir("thermal_zone1");
  write_attr(tz1, "temp", "45500\n");

  const auto cooling = thermal.make_subdir("cooling_device0");
  write_attr(cooling, "type", "Processor\n");
  write_attr(cooling, "temp", "50000\n");

  write_attr(thermal.path(), "not_a_dir", "12345");

  const auto snap = wattguard::read_thermal_snapshot(hwmon.path(), thermal.path());
  WG_CHECK(snap.sensors.size() == 2);

  WG_CHECK(snap.sensors[0].source == wattguard::ThermalSource::ThermalZone);
  WG_CHECK(snap.sensors[0].device == "acpitz");
  WG_CHECK(!snap.sensors[0].label.has_value());
  WG_CHECK(snap.sensors[0].channel == "thermal_zone0");
  WG_CHECK(approx_equal(snap.sensors[0].temperature_c, 39.0));

  WG_CHECK(snap.sensors[1].source == wattguard::ThermalSource::ThermalZone);
  WG_CHECK(snap.sensors[1].device == "thermal_zone1");
  WG_CHECK(snap.sensors[1].channel == "thermal_zone1");
  WG_CHECK(approx_equal(snap.sensors[1].temperature_c, 45.5));
}

void test_bounds_and_malformed_inputs() {
  TempDir hwmon;
  TempDir thermal;

  const auto dev = hwmon.make_subdir("hwmon0");
  write_attr(dev, "name", "  test_sensor\r\n");
  write_attr(dev, "temp1_input", " -5500 \r\n");
  write_attr(dev, "temp2_input", "-273150\n");
  write_attr(dev, "temp3_input", "-273151\n");
  write_attr(dev, "temp4_input", "1000000\n");
  write_attr(dev, "temp5_input", "1000001\n");
  write_attr(dev, "temp6_input", "not_a_num\n");
  write_attr(dev, "temp7_input", "42000abc\n");
  write_attr(dev, "temp8_input", "   \n");
  write_attr(dev, "temp_input", "30000\n");
  write_attr(dev, "tempX_input", "30000\n");
  std::filesystem::create_directories(dev / "temp9_input");

  const auto tz_bad = thermal.make_subdir("thermal_zone0");
  write_attr(tz_bad, "type", "badzone");
  write_attr(tz_bad, "temp", "bad");

  const auto snap = wattguard::read_thermal_snapshot(hwmon.path(), thermal.path());
  WG_CHECK(snap.sensors.size() == 3);

  // Sorted by channel: temp1, temp2, temp4
  WG_CHECK(snap.sensors[0].device == "test_sensor");
  WG_CHECK(snap.sensors[0].channel == "temp1");
  WG_CHECK(approx_equal(snap.sensors[0].temperature_c, -5.5));

  WG_CHECK(snap.sensors[1].channel == "temp2");
  WG_CHECK(approx_equal(snap.sensors[1].temperature_c, -273.15));

  WG_CHECK(snap.sensors[2].channel == "temp4");
  WG_CHECK(approx_equal(snap.sensors[2].temperature_c, 1000.0));
}

void test_sorting_hwmon_before_thermal_zone() {
  TempDir hwmon;
  TempDir thermal;

  const auto tz = thermal.make_subdir("thermal_zone0");
  write_attr(tz, "type", "aaa_zone\n");
  write_attr(tz, "temp", "30000\n");

  const auto hw = hwmon.make_subdir("hwmon0");
  write_attr(hw, "name", "zzz_hwmon\n");
  write_attr(hw, "temp1_input", "40000\n");

  const auto snap = wattguard::read_thermal_snapshot(hwmon.path(), thermal.path());
  WG_CHECK(snap.sensors.size() == 2);
  WG_CHECK(snap.sensors[0].source == wattguard::ThermalSource::Hwmon);
  WG_CHECK(snap.sensors[0].device == "zzz_hwmon");
  WG_CHECK(snap.sensors[1].source == wattguard::ThermalSource::ThermalZone);
  WG_CHECK(snap.sensors[1].device == "aaa_zone");
}

void test_nonexistent_roots() {
  const auto snap = wattguard::read_thermal_snapshot("/tmp/wattguard_missing_hwmon_root_987654",
                                                     "/tmp/wattguard_missing_thermal_root_987654");
  WG_CHECK(snap.sensors.empty());
}

void test_fifo_symlink_and_oversized_rejected() {
  TempDir hwmon;
  TempDir thermal;

  const auto dev = hwmon.make_subdir("hwmon0");
  write_attr(dev, "name", "safe_dev\n");

  // FIFO must not block or be ingested
  ::mkfifo((dev / "temp1_input").c_str(), 0600);

  // Leaf symlink must be rejected via O_NOFOLLOW
  const auto target = hwmon.path() / "real_temp";
  std::ofstream out(target, std::ios::binary);
  out << "42000\n";
  out.close();
  std::filesystem::create_symlink(target, dev / "temp2_input");

  // Oversized (>256 byte) line without newline must be rejected
  write_attr(dev, "temp3_input", std::string(300, '1'));

  // Valid channel still succeeds
  write_attr(dev, "temp4_input", "35000\n");

  const auto snap = wattguard::read_thermal_snapshot(hwmon.path(), thermal.path());
  WG_CHECK(snap.sensors.size() == 1);
  WG_CHECK(snap.sensors[0].channel == "temp4");
  WG_CHECK(approx_equal(snap.sensors[0].temperature_c, 35.0));
}

} // namespace

int main() {
  test_helpers();
  test_hwmon_k10temp_nvme_and_fallback();
  test_thermal_zone_and_cooling_device_filtering();
  test_bounds_and_malformed_inputs();
  test_sorting_hwmon_before_thermal_zone();
  test_nonexistent_roots();
  test_fifo_symlink_and_oversized_rejected();

  if (g_failures > 0) {
    std::cerr << g_failures << " check(s) failed\n";
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
