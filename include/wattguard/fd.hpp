#pragma once

#include <unistd.h>

#include <cerrno>
#include <utility>

namespace wattguard {

class UniqueFd {
public:
  UniqueFd() noexcept = default;
  explicit UniqueFd(int fd) noexcept : fd_(fd) {}
  ~UniqueFd() {
    reset();
  }
  UniqueFd(const UniqueFd &) = delete;
  UniqueFd &operator=(const UniqueFd &) = delete;
  UniqueFd(UniqueFd &&other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
  UniqueFd &operator=(UniqueFd &&other) noexcept {
    if (this != &other) {
      reset(other.release());
    }
    return *this;
  }

  [[nodiscard]] int get() const noexcept {
    return fd_;
  }
  [[nodiscard]] bool valid() const noexcept {
    return fd_ >= 0;
  }
  [[nodiscard]] explicit operator bool() const noexcept {
    return valid();
  }
  [[nodiscard]] int release() noexcept {
    return std::exchange(fd_, -1);
  }
  void reset(int new_fd = -1) noexcept {
    if (fd_ == new_fd) {
      return;
    }
    const int saved_errno = errno;
    if (fd_ >= 0) {
      ::close(fd_);
    }
    fd_ = new_fd;
    errno = saved_errno;
  }

private:
  int fd_ = -1;
};

} // namespace wattguard
