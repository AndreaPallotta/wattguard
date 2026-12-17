#include "wattguard/thermal.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>

namespace wattguard {
namespace {

constexpr std::int64_t kMinValidMillidegrees = -273150;
constexpr std::int64_t kMaxValidMillidegrees = 1000000;
constexpr double kMillidegreesPerCelsius = 1000.0;

constexpr std::size_t kMaxSysfsLineBytes = 256;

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

  int get() const noexcept {
    return fd_;
  }

private:
  int fd_ = -1;
};

std::string_view trim_ascii(std::string_view text) noexcept {
  constexpr std::string_view kWhitespace = " \t\r\n";
  const auto first = text.find_first_not_of(kWhitespace);
  if (first == std::string_view::npos) {
    return {};
  }
  const auto last = text.find_last_not_of(kWhitespace);
  return text.substr(first, last - first + 1);
}

std::optional<std::string> read_trimmed_line(const std::filesystem::path &path) {
  const ScopedFd fd(::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
  if (fd.get() < 0) {
    return std::nullopt;
  }

  struct stat st{};
  if (::fstat(fd.get(), &st) != 0 || (st.st_mode & S_IFMT) != S_IFREG) {
    return std::nullopt;
  }

  std::array<char, kMaxSysfsLineBytes + 1> buf{};
  std::size_t total = 0;
  bool done = false;
  while (!done && total < buf.size()) {
    const ssize_t n = ::read(fd.get(), buf.data() + total, buf.size() - total);
    if (n > 0) {
      total += static_cast<std::size_t>(n);
    } else if (n == 0) {
      done = true;
    } else if (errno != EINTR) {
      return std::nullopt;
    }
  }

  const std::string_view raw(buf.data(), total);
  const auto newline_pos = raw.find('\n');
  if (newline_pos == std::string_view::npos && total > kMaxSysfsLineBytes) {
    return std::nullopt;
  }

  const std::string_view first_line =
      newline_pos == std::string_view::npos ? raw : raw.substr(0, newline_pos);
  const auto trimmed = trim_ascii(first_line);
  if (trimmed.empty()) {
    return std::nullopt;
  }
  return std::string(trimmed);
}

std::optional<std::int64_t> parse_int64(std::string_view text) noexcept {
  const auto trimmed = trim_ascii(text);
  if (trimmed.empty()) {
    return std::nullopt;
  }

  std::int64_t value = 0;
  const char *const begin = trimmed.data();
  const char *const end = begin + trimmed.size();
  const auto [ptr, ec] = std::from_chars(begin, end, value);
  if (ec != std::errc{} || ptr != end) {
    return std::nullopt;
  }
  return value;
}

std::optional<std::int64_t> parse_millidegrees(const std::filesystem::path &path) {
  const auto raw = read_trimmed_line(path);
  if (!raw.has_value()) {
    return std::nullopt;
  }
  const auto value = parse_int64(*raw);
  if (!value.has_value() || *value < kMinValidMillidegrees || *value > kMaxValidMillidegrees) {
    return std::nullopt;
  }
  return value;
}

bool is_all_ascii_digits(std::string_view text) noexcept {
  if (text.empty()) {
    return false;
  }
  return std::all_of(text.begin(), text.end(), [](char ch) { return ch >= '0' && ch <= '9'; });
}

void process_hwmon_file(const std::filesystem::directory_entry &file_entry,
                        const std::filesystem::path &dir, const std::string &device,
                        std::vector<ThermalSensor> &sensors) {
  std::error_code entry_ec;
  if (!file_entry.is_regular_file(entry_ec) || entry_ec) {
    return;
  }

  const std::string filename = file_entry.path().filename().string();
  constexpr std::string_view kPrefix = "temp";
  constexpr std::string_view kSuffix = "_input";
  if (filename.size() <= kPrefix.size() + kSuffix.size() || !filename.starts_with(kPrefix) ||
      !filename.ends_with(kSuffix)) {
    return;
  }

  const std::string_view digits = std::string_view(filename).substr(
      kPrefix.size(), filename.size() - kPrefix.size() - kSuffix.size());
  if (!is_all_ascii_digits(digits)) {
    return;
  }

  const auto millidegrees = parse_millidegrees(file_entry.path());
  if (!millidegrees.has_value()) {
    return;
  }

  std::string channel = "temp";
  channel.append(digits);
  const auto label = read_trimmed_line(dir / (channel + "_label"));

  sensors.push_back(ThermalSensor{
      .source = ThermalSource::Hwmon,
      .device = device,
      .label = label,
      .channel = std::move(channel),
      .temperature_c = millidegrees_to_celsius(*millidegrees),
  });
}

void scan_hwmon_device(const std::filesystem::directory_entry &entry,
                       std::vector<ThermalSensor> &sensors) {
  std::error_code entry_ec;
  if (!entry.is_directory(entry_ec) || entry_ec) {
    return;
  }

  const auto &dir = entry.path();
  const std::string device = read_trimmed_line(dir / "name").value_or(dir.filename().string());

  std::error_code dev_ec;
  std::filesystem::directory_iterator it(dir, dev_ec);
  if (dev_ec) {
    return;
  }

  for (const std::filesystem::directory_iterator end; !dev_ec && it != end; it.increment(dev_ec)) {
    process_hwmon_file(*it, dir, device, sensors);
  }
}

void scan_hwmon_root(const std::filesystem::path &hwmon_root, std::vector<ThermalSensor> &sensors) {
  std::error_code ec;
  std::filesystem::directory_iterator it(hwmon_root, ec);
  if (ec) {
    return;
  }

  for (const std::filesystem::directory_iterator end; !ec && it != end; it.increment(ec)) {
    scan_hwmon_device(*it, sensors);
  }
}

void process_thermal_zone_entry(const std::filesystem::directory_entry &entry,
                                std::vector<ThermalSensor> &sensors) {
  std::error_code entry_ec;
  if (!entry.is_directory(entry_ec) || entry_ec) {
    return;
  }

  const auto &dir = entry.path();
  const std::string filename = dir.filename().string();
  if (!filename.starts_with("thermal_zone")) {
    return;
  }

  const auto millidegrees = parse_millidegrees(dir / "temp");
  if (!millidegrees.has_value()) {
    return;
  }

  const std::string device = read_trimmed_line(dir / "type").value_or(filename);
  sensors.push_back(ThermalSensor{
      .source = ThermalSource::ThermalZone,
      .device = device,
      .label = std::nullopt,
      .channel = filename,
      .temperature_c = millidegrees_to_celsius(*millidegrees),
  });
}

void scan_thermal_root(const std::filesystem::path &thermal_root,
                       std::vector<ThermalSensor> &sensors) {
  std::error_code ec;
  std::filesystem::directory_iterator it(thermal_root, ec);
  if (ec) {
    return;
  }

  for (const std::filesystem::directory_iterator end; !ec && it != end; it.increment(ec)) {
    process_thermal_zone_entry(*it, sensors);
  }
}

} // namespace

std::string_view to_string(ThermalSource source) noexcept {
  switch (source) {
  case ThermalSource::Hwmon:
    return "hwmon";
  case ThermalSource::ThermalZone:
    return "thermal_zone";
  }
  return "hwmon";
}

double millidegrees_to_celsius(std::int64_t millidegrees) noexcept {
  return static_cast<double>(millidegrees) / kMillidegreesPerCelsius;
}

ThermalSnapshot read_thermal_snapshot(const std::filesystem::path &hwmon_root,
                                      const std::filesystem::path &thermal_root) {
  ThermalSnapshot snapshot;
  scan_hwmon_root(hwmon_root, snapshot.sensors);
  scan_thermal_root(thermal_root, snapshot.sensors);

  std::sort(snapshot.sensors.begin(), snapshot.sensors.end(),
            [](const ThermalSensor &lhs, const ThermalSensor &rhs) {
              return std::tie(lhs.source, lhs.device, lhs.channel, lhs.label) <
                     std::tie(rhs.source, rhs.device, rhs.channel, rhs.label);
            });

  return snapshot;
}

} // namespace wattguard
