#include "wattguard/psi.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace wattguard {
namespace {

constexpr std::size_t kMaxPsiFileBytes = 4096;
constexpr std::string_view kAsciiWhitespace = " \t\r\n";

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

struct ParsedPsiLine {
  bool is_full = false;
  PsiMetric metric;
};

std::string_view trim_ascii(std::string_view text) noexcept {
  const auto first = text.find_first_not_of(kAsciiWhitespace);
  if (first == std::string_view::npos) {
    return {};
  }
  const auto last = text.find_last_not_of(kAsciiWhitespace);
  return text.substr(first, last - first + 1);
}

std::string_view next_token(std::string_view &rest) noexcept {
  const auto start = rest.find_first_not_of(kAsciiWhitespace);
  if (start == std::string_view::npos) {
    rest = {};
    return {};
  }
  rest.remove_prefix(start);
  const auto end = rest.find_first_of(kAsciiWhitespace);
  if (end == std::string_view::npos) {
    const auto token = rest;
    rest = {};
    return token;
  }
  const auto token = rest.substr(0, end);
  rest.remove_prefix(end);
  return token;
}

std::optional<double> parse_percent(std::string_view text) noexcept {
  if (text.empty()) {
    return std::nullopt;
  }
  double value = 0.0;
  const char *const begin = text.data();
  const char *const end = begin + text.size();
  const auto [ptr, ec] = std::from_chars(begin, end, value);
  if (ec != std::errc{} || ptr != end || !std::isfinite(value) || value < 0.0 || value > 100.0) {
    return std::nullopt;
  }
  return value;
}

std::optional<std::uint64_t> parse_uint64(std::string_view text) noexcept {
  if (text.empty()) {
    return std::nullopt;
  }
  std::uint64_t value = 0;
  const char *const begin = text.data();
  const char *const end = begin + text.size();
  const auto [ptr, ec] = std::from_chars(begin, end, value);
  if (ec != std::errc{} || ptr != end) {
    return std::nullopt;
  }
  return value;
}

std::optional<ParsedPsiLine> parse_psi_line_internal(std::string_view line) noexcept {
  std::string_view rest = trim_ascii(line);
  if (rest.empty()) {
    return std::nullopt;
  }

  const std::string_view kind = next_token(rest);
  ParsedPsiLine parsed;
  if (kind == "some") {
    parsed.is_full = false;
  } else if (kind == "full") {
    parsed.is_full = true;
  } else {
    return std::nullopt;
  }

  bool has_avg10 = false;
  bool has_avg60 = false;
  bool has_avg300 = false;
  bool has_total = false;

  for (std::string_view token = next_token(rest); !token.empty(); token = next_token(rest)) {
    const auto eq_pos = token.find('=');
    if (eq_pos == std::string_view::npos) {
      return std::nullopt;
    }

    const std::string_view key = token.substr(0, eq_pos);
    const std::string_view val = token.substr(eq_pos + 1);

    if (key == "avg10") {
      const auto num = parse_percent(val);
      if (has_avg10 || !num.has_value()) {
        return std::nullopt;
      }
      parsed.metric.avg10 = *num;
      has_avg10 = true;
    } else if (key == "avg60") {
      const auto num = parse_percent(val);
      if (has_avg60 || !num.has_value()) {
        return std::nullopt;
      }
      parsed.metric.avg60 = *num;
      has_avg60 = true;
    } else if (key == "avg300") {
      const auto num = parse_percent(val);
      if (has_avg300 || !num.has_value()) {
        return std::nullopt;
      }
      parsed.metric.avg300 = *num;
      has_avg300 = true;
    } else if (key == "total") {
      const auto num = parse_uint64(val);
      if (has_total || !num.has_value()) {
        return std::nullopt;
      }
      parsed.metric.total_us = *num;
      has_total = true;
    } else {
      return std::nullopt;
    }
  }

  if (!has_avg10 || !has_avg60 || !has_avg300 || !has_total) {
    return std::nullopt;
  }
  return parsed;
}

bool apply_psi_line(std::string_view line, PsiResource &resource) noexcept {
  const auto trimmed = trim_ascii(line);
  if (trimmed.empty()) {
    return true;
  }

  const auto parsed = parse_psi_line_internal(trimmed);
  if (!parsed.has_value()) {
    return false;
  }

  if (parsed->is_full) {
    if (resource.full.has_value()) {
      return false;
    }
    resource.full = parsed->metric;
  } else {
    if (resource.some.has_value()) {
      return false;
    }
    resource.some = parsed->metric;
  }
  return true;
}

} // namespace

std::optional<PsiMetric> parse_psi_metric_line(std::string_view line) noexcept {
  const auto parsed = parse_psi_line_internal(line);
  if (!parsed.has_value()) {
    return std::nullopt;
  }
  return parsed->metric;
}

std::optional<PsiResource> parse_psi_resource(std::string_view content) noexcept {
  PsiResource resource;
  std::size_t pos = 0;
  while (pos < content.size()) {
    const auto nl = content.find('\n', pos);
    const std::string_view line =
        nl == std::string_view::npos ? content.substr(pos) : content.substr(pos, nl - pos);
    if (!apply_psi_line(line, resource)) {
      return std::nullopt;
    }
    if (nl == std::string_view::npos) {
      pos = content.size();
    } else {
      pos = nl + 1;
    }
  }

  if (!resource.some.has_value()) {
    return std::nullopt;
  }
  return resource;
}

std::optional<PsiResource> read_psi_resource(const std::filesystem::path &file_path) {
  const ScopedFd fd(::open(file_path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
  if (fd.get() < 0) {
    return std::nullopt;
  }

  struct stat st{};
  if (::fstat(fd.get(), &st) != 0 || (st.st_mode & S_IFMT) != S_IFREG) {
    return std::nullopt;
  }

  std::array<char, kMaxPsiFileBytes + 1> buf{};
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

  if (total > kMaxPsiFileBytes) {
    return std::nullopt;
  }

  return parse_psi_resource(std::string_view(buf.data(), total));
}

PsiSnapshot read_psi_snapshot(const std::filesystem::path &psi_root) {
  return PsiSnapshot{
      .cpu = read_psi_resource(psi_root / "cpu"),
      .memory = read_psi_resource(psi_root / "memory"),
      .io = read_psi_resource(psi_root / "io"),
  };
}

} // namespace wattguard
