#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string_view>

namespace wattguard {

inline constexpr std::string_view kDefaultPsiRoot = "/proc/pressure";

struct PsiMetric {
  double avg10 = 0.0;
  double avg60 = 0.0;
  double avg300 = 0.0;
  std::uint64_t total_us = 0;
};

struct PsiResource {
  std::optional<PsiMetric> some;
  std::optional<PsiMetric> full;
};

struct PsiSnapshot {
  std::optional<PsiResource> cpu;
  std::optional<PsiResource> memory;
  std::optional<PsiResource> io;
};

[[nodiscard]] std::optional<PsiMetric> parse_psi_metric_line(std::string_view line) noexcept;
[[nodiscard]] std::optional<PsiResource> parse_psi_resource(std::string_view content) noexcept;
[[nodiscard]] std::optional<PsiResource> read_psi_resource(const std::filesystem::path &file_path);
[[nodiscard]] PsiSnapshot
read_psi_snapshot(const std::filesystem::path &psi_root = kDefaultPsiRoot);

} // namespace wattguard
