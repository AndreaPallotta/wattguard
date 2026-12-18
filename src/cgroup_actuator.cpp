#include "wattguard/actuator.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <system_error>

#include "wattguard/fd.hpp"

namespace wattguard {
namespace {

constexpr std::size_t kMaxCgroupBytes = 4096;

bool valid_slice_component(std::string_view seg) noexcept {
  return !seg.empty() && seg != "." && seg != ".." &&
         seg.find_first_not_of(
             "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.@-") ==
             std::string_view::npos;
}

UniqueFd open_confined_dir(const std::filesystem::path &root, std::string_view slice,
                           std::string &error) {
  if (slice.empty() || slice.front() == '/' || slice.back() == '/') {
    error = "invalid cgroup slice path";
    return {};
  }
  UniqueFd dir(::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
  if (!dir.valid()) {
    error =
        "failed opening cgroup root: " + std::error_code(errno, std::generic_category()).message();
    return {};
  }
  for (std::size_t pos = 0; pos < slice.size();) {
    const auto slash = slice.find('/', pos);
    const auto seg =
        (slash == std::string_view::npos) ? slice.substr(pos) : slice.substr(pos, slash - pos);
    if (!valid_slice_component(seg)) {
      error = "unsafe cgroup slice component";
      return {};
    }
    const std::string seg_str(seg);
    UniqueFd next(
        ::openat(dir.get(), seg_str.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (!next.valid()) {
      error = "failed opening slice dir '" + seg_str +
              "': " + std::error_code(errno, std::generic_category()).message();
      return {};
    }
    dir = std::move(next);
    pos = (slash == std::string_view::npos) ? slice.size() : slash + 1;
  }
  return dir;
}

std::optional<std::string> read_cgroup_file(int dir_fd, const char *file, std::string &error) {
  const UniqueFd fd(::openat(dir_fd, file, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
  struct stat st{};
  if (!fd.valid() || ::fstat(fd.get(), &st) != 0 || (st.st_mode & S_IFMT) != S_IFREG) {
    error = std::string("failed reading cgroup control '") + file + "'";
    return std::nullopt;
  }
  std::string out(kMaxCgroupBytes, '\0');
  std::size_t total = 0;
  ssize_t n = 0;
  while (total < out.size() &&
         ((n = ::read(fd.get(), out.data() + total, out.size() - total)) > 0 ||
          (n < 0 && errno == EINTR)))
    total += n > 0 ? static_cast<std::size_t>(n) : 0;
  if (n < 0 || total >= kMaxCgroupBytes) {
    error = std::string("cgroup control read overflow/error: ") + file;
    return std::nullopt;
  }
  out.resize(total);
  return out;
}

bool write_all(int fd, const char *file, std::string_view data, std::string &error) {
  std::size_t written = 0;
  while (written < data.size()) {
    const ssize_t n = ::write(fd, data.data() + written, data.size() - written);
    if (n > 0) {
      written += static_cast<std::size_t>(n);
    } else if (n < 0 && errno == EINTR) {
    } else {
      const int ec = (n == 0) ? EIO : errno;
      error = std::string("failed writing cgroup control '") + file +
              "': " + std::error_code(ec, std::generic_category()).message();
      return false;
    }
  }
  return true;
}

bool write_cgroup_file(int dir_fd, const char *file, std::string_view data, bool per_line,
                       std::string &error) {
  const UniqueFd fd(
      ::openat(dir_fd, file, O_WRONLY | O_TRUNC | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
  struct stat st{};
  if (!fd.valid() || ::fstat(fd.get(), &st) != 0 || (st.st_mode & S_IFMT) != S_IFREG) {
    error = std::string("failed opening cgroup control '") + file + "' for write";
    return false;
  }
  if (!per_line)
    return write_all(fd.get(), file, data, error);
  for (std::size_t pos = 0; pos < data.size();) {
    const auto nl = data.find('\n', pos);
    const auto end = (nl == std::string_view::npos) ? data.size() : nl + 1;
    if (!write_all(fd.get(), file, data.substr(pos, end - pos), error))
      return false;
    pos = end;
  }
  return true;
}

bool is_digs(std::string_view s) noexcept {
  return !s.empty() && s.find_first_not_of("0123456789") == std::string_view::npos;
}

bool valid_cpu_max(std::string_view v) noexcept {
  const auto sp = v.find(' ');
  const auto per = (sp != std::string_view::npos) ? v.substr(sp + 1) : std::string_view{};
  return sp != std::string_view::npos && (v.substr(0, sp) == "max" || is_digs(v.substr(0, sp))) &&
         is_digs(per) && per.find_first_not_of('0') != std::string_view::npos;
}

bool valid_memory_high(std::string_view v) noexcept {
  return !v.empty() && (v == "max" || is_digs(v) ||
                        (std::string_view("KMGT").find(v.back()) != std::string_view::npos &&
                         is_digs(v.substr(0, v.size() - 1))));
}

} // namespace

CgroupActuator::CgroupActuator(std::filesystem::path cgroup_root, bool dry_run)
    : cgroup_root_(std::move(cgroup_root)), dry_run_(dry_run) {}

ActuatorResult CgroupActuator::apply(const PolicyDecision &decision) {
  const auto &cg = decision.cgroup;
  if (cg.empty())
    return {true, {}};
  if (cg.slice.empty())
    return {false, "cgroup override requires non-empty slice"};
  std::vector<std::pair<const char *, std::string>> ops;
  if (cg.cpu_weight) {
    if (*cg.cpu_weight < 1 || *cg.cpu_weight > 10000)
      return {false, "invalid cpu.weight"};
    ops.emplace_back("cpu.weight", std::to_string(*cg.cpu_weight));
  }
  if (cg.io_weight) {
    if (*cg.io_weight < 1 || *cg.io_weight > 10000)
      return {false, "invalid io.weight"};
    ops.emplace_back("io.weight", "default " + std::to_string(*cg.io_weight));
  }
  if (cg.cpu_max) {
    if (!valid_cpu_max(*cg.cpu_max))
      return {false, "invalid cpu.max"};
    ops.emplace_back("cpu.max", *cg.cpu_max);
  }
  if (cg.memory_high) {
    if (!valid_memory_high(*cg.memory_high))
      return {false, "invalid memory.high"};
    ops.emplace_back("memory.high", *cg.memory_high);
  }
  if (ops.empty())
    return {true, {}};

  std::string err;
  const UniqueFd dir = open_confined_dir(cgroup_root_, cg.slice, err);
  if (!dir.valid())
    return {false, std::move(err)};
  if (dry_run_)
    return {true, {}};

  for (const auto &[file, val] : ops) {
    const auto rel = std::filesystem::path(cg.slice) / file;
    if (std::none_of(baselines_.begin(), baselines_.end(),
                     [&](const SavedValue &s) { return s.rel_file == rel; })) {
      const auto orig = read_cgroup_file(dir.get(), file, err);
      if (!orig)
        return {false, std::move(err)};
      baselines_.push_back(SavedValue{rel, *orig});
    }
    if (!write_cgroup_file(dir.get(), file, val, std::string_view(file) == "io.weight", err))
      return {false, std::move(err)};
  }
  return {true, {}};
}

ActuatorResult CgroupActuator::rollback() {
  if (dry_run_ || baselines_.empty())
    return {true, {}};
  ActuatorResult overall{true, {}};
  std::vector<SavedValue> failed;
  for (auto it = baselines_.rbegin(); it != baselines_.rend(); ++it) {
    std::string err;
    const auto slice = it->rel_file.parent_path().string();
    const auto file = it->rel_file.filename().string();
    const UniqueFd dir = open_confined_dir(cgroup_root_, slice, err);
    if (!dir.valid() ||
        !write_cgroup_file(dir.get(), file.c_str(), it->baseline, file == "io.weight", err)) {
      overall.ok = false;
      if (!overall.error.empty())
        overall.error += "; ";
      overall.error += err;
      failed.push_back(std::move(*it));
    }
  }
  std::reverse(failed.begin(), failed.end());
  baselines_ = std::move(failed);
  return overall;
}

} // namespace wattguard
