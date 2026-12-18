#include "wattguard/ipc.hpp"

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <system_error>

namespace wattguard {
namespace {

constexpr std::size_t kMaxRequestBytes = 256;
constexpr std::size_t kMaxResponseBytes = 1048576;
using Deadline = std::chrono::steady_clock::time_point;

bool set_err(std::string &err, std::string_view prefix, int code = 0) {
  err = code ? std::string(prefix) + ": " + std::error_code(code, std::generic_category()).message()
             : std::string(prefix);
  return false;
}

bool fill_unix_addr(const std::filesystem::path &path, struct sockaddr_un &addr,
                    socklen_t &addr_len, std::string &error) {
  const std::string &raw = path.native();
  if (raw.empty() || !path.has_filename() || raw.find('\0') != std::string::npos ||
      raw.size() >= sizeof(addr.sun_path))
    return set_err(error, "invalid or too-long Unix socket path");
  addr = {};
  addr.sun_family = AF_UNIX;
  std::memcpy(addr.sun_path, raw.data(), raw.size());
  addr_len = static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) + raw.size() + 1U);
  return true;
}

bool wait_fd(int fd, short events, Deadline deadline, std::string &error) {
  for (;;) {
    const auto rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            deadline - std::chrono::steady_clock::now())
                            .count();
    if (rem_ms <= 0)
      return set_err(error, "IPC timed out");
    const int poll_ms = rem_ms > 60000 ? 60000 : static_cast<int>(rem_ms);
    struct pollfd pfd{fd, events, 0};
    const int rc = ::poll(&pfd, 1, poll_ms);
    if (rc < 0 && errno == EINTR) {
    } else if (rc == 0) {
      return set_err(error, "IPC timed out");
    } else if (rc < 0) {
      return set_err(error, "IPC poll failed", errno);
    } else if ((pfd.revents & POLLNVAL) != 0) {
      return set_err(error, "IPC invalid fd");
    } else {
      return true;
    }
  }
}

bool send_all(int fd, std::string_view data, Deadline deadline, std::string &error) {
  for (std::size_t sent = 0; sent < data.size();) {
    const ssize_t n = ::send(fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
    if (n > 0)
      sent += static_cast<std::size_t>(n);
    else if (n < 0 && errno == EINTR) {
    } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      if (!wait_fd(fd, POLLOUT, deadline, error))
        return false;
    } else
      return set_err(error, "IPC write failed", n == 0 ? EPIPE : errno);
  }
  return true;
}

bool recv_bounded(int fd, std::size_t max_bytes, bool stop_nl, Deadline deadline, std::string &out,
                  std::string &error) {
  std::array<char, 4096> buf{};
  out.clear();
  for (bool done = false; !done;) {
    const ssize_t n = ::recv(fd, buf.data(), buf.size(), 0);
    if (n > 0) {
      const std::string_view chunk(buf.data(), static_cast<std::size_t>(n));
      const auto nl = stop_nl ? chunk.find('\n') : std::string_view::npos;
      const auto take = (nl != std::string_view::npos) ? nl : chunk.size();
      if (stop_nl && chunk.substr(0, take).find('\0') != std::string_view::npos)
        return set_err(error, "IPC embedded NUL byte");
      if (out.size() + take > max_bytes)
        return set_err(error, "IPC message exceeds size limit");
      out.append(chunk.substr(0, take));
      if (nl != std::string_view::npos) {
        if (!out.empty() && out.back() == '\r')
          out.pop_back();
        return true;
      }
    } else if (n == 0) {
      done = !stop_nl;
      if (stop_nl)
        return set_err(error, "IPC unexpected EOF");
    } else if (errno == EINTR) {
    } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
      if (!wait_fd(fd, POLLIN, deadline, error))
        return false;
    } else
      return set_err(error, "IPC read failed", errno);
  }
  return true;
}

} // namespace

std::filesystem::path default_socket_path() {
  if (::geteuid() != 0 && ::geteuid() == ::getuid())
    if (const char *rt = std::getenv("XDG_RUNTIME_DIR"); rt && rt[0] != '\0')
      return std::filesystem::path(rt) / "wattguard.sock";
  return "/run/wattguard/wattguard.sock";
}

IpcServer::IpcServer(IpcServer &&other) noexcept
    : fd_(std::move(other.fd_)), dir_fd_(std::move(other.dir_fd_)), leaf_(std::move(other.leaf_)),
      socket_path_(std::move(other.socket_path_)) {
  other.socket_path_.clear();
  other.leaf_.clear();
}

IpcServer &IpcServer::operator=(IpcServer &&other) noexcept {
  if (this != &other) {
    cleanup();
    fd_ = std::move(other.fd_);
    dir_fd_ = std::move(other.dir_fd_);
    leaf_ = std::move(other.leaf_);
    socket_path_ = std::move(other.socket_path_);
    other.socket_path_.clear();
    other.leaf_.clear();
  }
  return *this;
}

IpcServer::~IpcServer() {
  cleanup();
}

void IpcServer::cleanup() noexcept {
  if (fd_.valid() && dir_fd_.valid() && !leaf_.empty()) {
    struct stat st{};
    if (::fstatat(dir_fd_.get(), leaf_.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0 &&
        (st.st_mode & S_IFMT) == S_IFSOCK && st.st_uid == ::geteuid())
      ::unlinkat(dir_fd_.get(), leaf_.c_str(), 0);
  }
  leaf_.clear();
  socket_path_.clear();
  dir_fd_.reset();
  fd_.reset();
}

std::optional<IpcServer> IpcServer::listen(const std::filesystem::path &socket_path,
                                           std::string &error) {
  struct sockaddr_un addr{};
  socklen_t addr_len = 0;
  if (!fill_unix_addr(socket_path, addr, addr_len, error))
    return std::nullopt;
  const std::filesystem::path parent =
      socket_path.has_parent_path() ? socket_path.parent_path() : std::filesystem::path(".");
  UniqueFd dir_fd(::open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
  struct stat dst{};
  const uid_t euid = ::geteuid();
  if (!dir_fd.valid() || ::fstat(dir_fd.get(), &dst) != 0) {
    (void)set_err(error, "missing socket directory", errno);
    return std::nullopt;
  }
  if ((dst.st_uid != euid && dst.st_uid != 0) || (dst.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
    (void)set_err(error, "untrusted socket directory permissions");
    return std::nullopt;
  }
  std::string leaf = socket_path.filename().string();
  struct stat st{};
  if (::fstatat(dir_fd.get(), leaf.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0) {
    if ((st.st_mode & S_IFMT) != S_IFSOCK || (st.st_uid != euid && euid != 0)) {
      error = "refusing to overwrite non-socket or foreign path: " + socket_path.string();
      return std::nullopt;
    }
    if (::unlinkat(dir_fd.get(), leaf.c_str(), 0) != 0) {
      (void)set_err(error, "failed removing stale socket", errno);
      return std::nullopt;
    }
  }
  struct sockaddr_un proc_addr{};
  socklen_t proc_len = 0;
  const std::filesystem::path proc_path =
      std::filesystem::path("/proc/self/fd") / std::to_string(dir_fd.get()) / leaf;
  if (!fill_unix_addr(proc_path, proc_addr, proc_len, error))
    return std::nullopt;
  UniqueFd fd(::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
  if (!fd.valid()) {
    (void)set_err(error, "socket(AF_UNIX) failed", errno);
    return std::nullopt;
  }
  if (::bind(fd.get(), reinterpret_cast<const struct sockaddr *>(&proc_addr), proc_len) != 0) {
    (void)set_err(error, "bind(" + socket_path.string() + ") failed", errno);
    return std::nullopt;
  }
  if (::fstatat(dir_fd.get(), leaf.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0 ||
      (st.st_mode & S_IFMT) != S_IFSOCK || st.st_uid != euid ||
      ::fchmodat(dir_fd.get(), leaf.c_str(), 0660, 0) != 0 || ::listen(fd.get(), 16) != 0) {
    const int saved = errno;
    ::unlinkat(dir_fd.get(), leaf.c_str(), 0);
    (void)set_err(error, "chmod/listen failed", saved);
    return std::nullopt;
  }
  IpcServer srv;
  srv.fd_ = std::move(fd);
  srv.dir_fd_ = std::move(dir_fd);
  srv.leaf_ = std::move(leaf);
  srv.socket_path_ = socket_path;
  return srv;
}

void IpcServer::accept_and_handle(const std::function<std::string(std::string_view)> &handler,
                                  int io_timeout_ms) {
  if (!fd_.valid())
    return;
  for (int count = 0; count < 16; ++count) {
    const UniqueFd client(::accept4(fd_.get(), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC));
    if (!client.valid()) {
      count = (errno == EINTR) ? (count - 1) : 16;
    } else {
      const int bounded_ms =
          (io_timeout_ms < 1) ? 1 : (io_timeout_ms > 60000 ? 60000 : io_timeout_ms);
      const Deadline dl = std::chrono::steady_clock::now() + std::chrono::milliseconds(bounded_ms);
      struct ucred cred{};
      socklen_t clen = sizeof(cred);
      std::string cmd, err;
      const uid_t euid = ::geteuid();
      if (::getsockopt(client.get(), SOL_SOCKET, SO_PEERCRED, &cred, &clen) == 0 &&
          (cred.uid == euid || cred.uid == 0)) {
        const std::string reply = recv_bounded(client.get(), kMaxRequestBytes, true, dl, cmd, err)
                                      ? handler(cmd)
                                      : std::string("ERR invalid or oversized request\n");
        (void)send_all(client.get(), reply, dl, err);
      }
    }
  }
}

std::optional<std::string> ipc_request(const std::filesystem::path &socket_path,
                                       std::string_view command, std::string &error,
                                       int timeout_ms) {
  if (command.empty() || command.size() + 1 >= kMaxRequestBytes ||
      command.find_first_of("\r\n\0", 0, 3) != std::string_view::npos) {
    (void)set_err(error, "invalid IPC command");
    return std::nullopt;
  }
  struct sockaddr_un addr{};
  socklen_t addr_len = 0;
  if (!fill_unix_addr(socket_path, addr, addr_len, error))
    return std::nullopt;
  const int bounded_ms = (timeout_ms < 1) ? 1 : (timeout_ms > 60000 ? 60000 : timeout_ms);
  const Deadline dl = std::chrono::steady_clock::now() + std::chrono::milliseconds(bounded_ms);
  const UniqueFd fd(::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
  if (!fd.valid()) {
    (void)set_err(error, "socket(AF_UNIX) failed", errno);
    return std::nullopt;
  }
  if (::connect(fd.get(), reinterpret_cast<const struct sockaddr *>(&addr), addr_len) != 0) {
    if (errno != EINPROGRESS) {
      (void)set_err(error, "connect(" + socket_path.string() + ") failed", errno);
      return std::nullopt;
    }
    int so_err = 0;
    socklen_t so_len = sizeof(so_err);
    if (!wait_fd(fd.get(), POLLOUT, dl, error))
      return std::nullopt;
    if (::getsockopt(fd.get(), SOL_SOCKET, SO_ERROR, &so_err, &so_len) != 0 || so_err != 0) {
      (void)set_err(error, "connect failed", so_err != 0 ? so_err : errno);
      return std::nullopt;
    }
  }
  std::string wire(command);
  wire.push_back('\n');
  std::string out;
  if (!send_all(fd.get(), wire, dl, error) ||
      !recv_bounded(fd.get(), kMaxResponseBytes, false, dl, out, error))
    return std::nullopt;
  return out;
}

} // namespace wattguard
