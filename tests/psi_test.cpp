#include "wattguard/psi.hpp"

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
    path_ =
        base / ("wattguard_psi_test_" + std::to_string(getpid()) + "_" + std::to_string(counter++));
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

private:
  std::filesystem::path path_;
};

void write_file_str(const std::filesystem::path &path, std::string_view content) {
  std::ofstream out(path, std::ios::binary);
  out << content;
}

void test_parse_psi_metric_line_valid() {
  const auto some = wattguard::parse_psi_metric_line(
      "some avg10=55.58 avg60=55.71 avg300=54.87 total=20492868453");
  WG_CHECK(some.has_value());
  WG_CHECK(approx_equal(some->avg10, 55.58));
  WG_CHECK(approx_equal(some->avg60, 55.71));
  WG_CHECK(approx_equal(some->avg300, 54.87));
  WG_CHECK(some->total_us == 20492868453ULL);

  const auto full =
      wattguard::parse_psi_metric_line("  full\tavg10=0.00  avg60=100.00 avg300=12.5 total=0 \r\n");
  WG_CHECK(full.has_value());
  WG_CHECK(approx_equal(full->avg10, 0.0));
  WG_CHECK(approx_equal(full->avg60, 100.0));
  WG_CHECK(approx_equal(full->avg300, 12.5));
  WG_CHECK(full->total_us == 0ULL);
}

void test_parse_psi_metric_line_invalid() {
  WG_CHECK(!wattguard::parse_psi_metric_line("").has_value());
  WG_CHECK(!wattguard::parse_psi_metric_line("   \t\r\n").has_value());
  WG_CHECK(!wattguard::parse_psi_metric_line("other avg10=0.00 avg60=0.00 avg300=0.00 total=0")
                .has_value());
  WG_CHECK(!wattguard::parse_psi_metric_line("some avg10=-0.01 avg60=0.00 avg300=0.00 total=0")
                .has_value());
  WG_CHECK(!wattguard::parse_psi_metric_line("some avg10=100.01 avg60=0.00 avg300=0.00 total=0")
                .has_value());
  WG_CHECK(!wattguard::parse_psi_metric_line("some avg10=0.00 avg60=nan avg300=0.00 total=0")
                .has_value());
  WG_CHECK(!wattguard::parse_psi_metric_line("some avg10=0.00 avg60=0.00 avg300=inf total=0")
                .has_value());
  WG_CHECK(!wattguard::parse_psi_metric_line("some avg10=0.00 avg60=0.00 avg300=0.00 total=-1")
                .has_value());
  WG_CHECK(!wattguard::parse_psi_metric_line("some avg10=1.5x avg60=0.00 avg300=0.00 total=0")
                .has_value());
  WG_CHECK(!wattguard::parse_psi_metric_line("some avg10=0.00 avg10=0.00 avg300=0.00 total=0")
                .has_value());
  WG_CHECK(!wattguard::parse_psi_metric_line("some avg10=0.00 avg60=0.00 total=0").has_value());
  WG_CHECK(!wattguard::parse_psi_metric_line("some avg10=0.00 avg60=0.00 avg300=0.00 total=0 foo=1")
                .has_value());
  WG_CHECK(!wattguard::parse_psi_metric_line("some avg10_0.00 avg60=0.00 avg300=0.00 total=0")
                .has_value());
  WG_CHECK(
      !wattguard::parse_psi_metric_line("some avg10= avg60=0.00 avg300=0.00 total=0").has_value());
}

void test_parse_psi_resource() {
  const auto cpu_some_only =
      wattguard::parse_psi_resource("some avg10=1.25 avg60=0.50 avg300=0.10 total=88925654\n");
  WG_CHECK(cpu_some_only.has_value());
  WG_CHECK(cpu_some_only->some.has_value());
  WG_CHECK(!cpu_some_only->full.has_value());
  WG_CHECK(approx_equal(cpu_some_only->some->avg10, 1.25));
  WG_CHECK(cpu_some_only->some->total_us == 88925654ULL);

  const auto io_both = wattguard::parse_psi_resource(
      "\n"
      "some avg10=55.58 avg60=55.71 avg300=54.87 total=20492868453\n"
      "  \n"
      "full avg10=55.09 avg60=55.03 avg300=54.02 total=19959279350\n");
  WG_CHECK(io_both.has_value());
  WG_CHECK(io_both->some.has_value() && io_both->full.has_value());
  WG_CHECK(approx_equal(io_both->some->avg60, 55.71));
  WG_CHECK(approx_equal(io_both->full->avg300, 54.02));
  WG_CHECK(io_both->full->total_us == 19959279350ULL);

  // Invalid resource shapes
  WG_CHECK(!wattguard::parse_psi_resource("").has_value());
  WG_CHECK(!wattguard::parse_psi_resource("full avg10=0.00 avg60=0.00 avg300=0.00 total=0\n")
                .has_value());
  WG_CHECK(!wattguard::parse_psi_resource("some avg10=0.00 avg60=0.00 avg300=0.00 total=1\n"
                                          "some avg10=0.00 avg60=0.00 avg300=0.00 total=2\n")
                .has_value());
  WG_CHECK(!wattguard::parse_psi_resource("some avg10=0.00 avg60=0.00 avg300=0.00 total=1\n"
                                          "full avg10=0.00 avg60=0.00 avg300=0.00 total=2\n"
                                          "full avg10=0.00 avg60=0.00 avg300=0.00 total=3\n")
                .has_value());
  WG_CHECK(!wattguard::parse_psi_resource("some avg10=0.00 avg60=0.00 avg300=0.00 total=1\n"
                                          "garbage line\n")
                .has_value());
}

void test_read_psi_snapshot_fixtures() {
  TempDir root;
  write_file_str(root.path() / "cpu", "some avg10=2.50 avg60=1.75 avg300=0.90 total=123456\n");
  write_file_str(root.path() / "memory", "some avg10=0.10 avg60=0.20 avg300=0.30 total=828148\n"
                                         "full avg10=0.05 avg60=0.10 avg300=0.15 total=686865\n");
  write_file_str(root.path() / "io", "some avg10=10.00 avg60=11.00 avg300=12.00 total=5000\n"
                                     "full avg10=8.00 avg60=9.00 avg300=10.00 total=4000\n");

  const auto snap = wattguard::read_psi_snapshot(root.path());
  WG_CHECK(snap.cpu.has_value() && snap.cpu->some.has_value() && !snap.cpu->full.has_value());
  WG_CHECK(approx_equal(snap.cpu->some->avg10, 2.50));

  WG_CHECK(snap.memory.has_value() && snap.memory->some.has_value() &&
           snap.memory->full.has_value());
  WG_CHECK(snap.memory->full->total_us == 686865ULL);

  WG_CHECK(snap.io.has_value() && snap.io->some.has_value() && snap.io->full.has_value());
  WG_CHECK(approx_equal(snap.io->full->avg10, 8.0));
}

void test_partial_missing_and_unsafe_files() {
  TempDir root;
  // Partial: only cpu exists; memory is a FIFO; io is a symlink; exact 4096-byte file works; 4097
  // fails
  write_file_str(root.path() / "cpu", "some avg10=0.00 avg60=0.00 avg300=0.00 total=1\n");
  ::mkfifo((root.path() / "memory").c_str(), 0600);

  const auto target = root.path() / "real_io";
  write_file_str(target, "some avg10=1.00 avg60=1.00 avg300=1.00 total=1\n");
  std::filesystem::create_symlink(target, root.path() / "io");

  const auto snap = wattguard::read_psi_snapshot(root.path());
  WG_CHECK(snap.cpu.has_value());
  WG_CHECK(!snap.memory.has_value());
  WG_CHECK(!snap.io.has_value());

  // Exact 4096-byte file should succeed; 4097-byte file should be rejected
  const std::string base_line = "some avg10=3.25 avg60=2.00 avg300=1.00 total=99\n";
  const auto exact_path = root.path() / "exact_4096";
  write_file_str(exact_path, std::string(4096 - base_line.size(), ' ') + base_line);
  const auto exact_res = wattguard::read_psi_resource(exact_path);
  WG_CHECK(exact_res.has_value() && exact_res->some.has_value());
  WG_CHECK(approx_equal(exact_res->some->avg10, 3.25));

  const auto over_path = root.path() / "over_4097";
  write_file_str(over_path, std::string(4097 - base_line.size(), ' ') + base_line);
  WG_CHECK(!wattguard::read_psi_resource(over_path).has_value());

  const auto missing = wattguard::read_psi_snapshot("/tmp/wattguard_missing_psi_root_987654");
  WG_CHECK(!missing.cpu.has_value());
  WG_CHECK(!missing.memory.has_value());
  WG_CHECK(!missing.io.has_value());
}

} // namespace

int main() {
  test_parse_psi_metric_line_valid();
  test_parse_psi_metric_line_invalid();
  test_parse_psi_resource();
  test_read_psi_snapshot_fixtures();
  test_partial_missing_and_unsafe_files();

  if (g_failures > 0) {
    std::cerr << g_failures << " check(s) failed\n";
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
