#include "wattguard/ipc.hpp"

#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <system_error>

namespace wattguard {
namespace {

constexpr std::size_t kMaxRequestBytes = 256;
constexpr std::size_t kMaxResponseBytes = 1048576;

std::string errno_msg(int err) {
  return std::error_code(err, std::generic_category()).message();
}

bool set_err(std::string &err, std::string_view prefix, int code = 0) {
  err = code ? std::string(prefix) + ": " + errno_msg(code) : std::string(prefix);
  return false;
}

bool fill_unix_addr(const std::filesystem::path &path, struct sockaddr_un &addr,
                    socklen_t &addr_len, std::string &error) {
  const std::string &raw = path.native();
  if (raw.empty() || raw.find('\0') != std::string::npos || raw.size() >= sizeof(addr.sun_path))
    return set_err(error, "invalid or too-long Unix socket path");
  addr = {};
  addr.sun_family = AF_UNIX;
  std::memcpy(addr.sun_path, raw.data(), raw.size());
  addr_len = static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) + raw.size() + 1U);
  return true;
}

bool wait_fd(int fd, short events, int timeout_ms, std::string &error) {
  struct pollfd pfd{fd, events, 0};
  int rc = 0;
  while ((rc = ::poll(&pfd, 1, timeout_ms)) < 0 && errno == EINTR) {
  }
  if (rc == 0)
    return set_err(error, "IPC timed out");
  if (rc < 0)
    return set_err(error, "IPC poll failed", errno);
  if ((pfd.revents & POLLNVAL) != 0)
    return set_err(error, "IPC invalid fd");
  return true;
}

bool send_all(int fd, std::string_view data, int timeout_ms, std::string &error) {
  for (std::size_t sent = 0; sent < data.size();) {
    const ssize_t n = ::send(fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
    if (n > 0)
      sent += static_cast<std::size_t>(n);
    else if (n < 0 && errno == EINTR) {
    } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      if (!wait_fd(fd, POLLOUT, timeout_ms, error))
        return false;
    } else
      return set_err(error, "IPC write failed", n == 0 ? EPIPE : errno);
  }
  return true;
}

bool recv_bounded(int fd, std::size_t max_bytes, bool stop_nl, int timeout_ms, std::string &out,
                  std::string &error) {
  std::array<char, 4096> buf{};
  out.clear();
  for (bool done = false; !done;) {
    const ssize_t n = ::recv(fd, buf.data(), buf.size(), 0);
    if (n > 0) {
      const std::string_view chunk(buf.data(), static_cast<std::size_t>(n));
      const auto nl = stop_nl ? chunk.find('\n') : std::string_view::npos;
      const auto take = (nl != std::string_view::npos) ? nl : chunk.size();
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
      if (!wait_fd(fd, POLLIN, timeout_ms, error))
        return false;
    } else {
      return set_err(error, "IPC read failed", errno);
    }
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
    : fd_(std::move(other.fd_)), socket_path_(std::move(other.socket_path_)) {
  other.socket_path_.clear();
}

IpcServer &IpcServer::operator=(IpcServer &&other) noexcept {
  if (this != &other) {
    cleanup();
    fd_ = std::move(other.fd_);
    socket_path_ = std::move(other.socket_path_);
    other.socket_path_.clear();
  }
  return *this;
}

IpcServer::~IpcServer() {
  cleanup();
}

void IpcServer::cleanup() noexcept {
  if (fd_.valid() && !socket_path_.empty()) {
    ::unlink(socket_path_.c_str());
    socket_path_.clear();
  }
  fd_.reset();
}

std::optional<IpcServer> IpcServer::listen(const std::filesystem::path &socket_path,
                                           std::string &error) {
  struct sockaddr_un addr{};
  socklen_t addr_len = 0;
  if (!fill_unix_addr(socket_path, addr, addr_len, error))
    return std::nullopt;
  struct stat st{};
  if (::lstat(socket_path.c_str(), &st) == 0) {
    const uid_t euid = ::geteuid();
    if ((st.st_mode & S_IFMT) != S_IFSOCK || (st.st_uid != euid && euid != 0)) {
      error = "refusing to overwrite non-socket or foreign path: " + socket_path.string();
      return std::nullopt;
    }
    if (::unlink(socket_path.c_str()) != 0) {
      (void)set_err(error, "failed removing stale socket", errno);
      return std::nullopt;
    }
  }
  UniqueFd fd(::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
  if (!fd.valid()) {
    (void)set_err(error, "socket(AF_UNIX) failed", errno);
    return std::nullopt;
  }
  const mode_t old_umask = ::umask(0117);
  const int bind_rc = ::bind(fd.get(), reinterpret_cast<const struct sockaddr *>(&addr), addr_len);
  const int bind_err = errno;
  ::umask(old_umask);
  if (bind_rc != 0) {
    (void)set_err(error, "bind(" + socket_path.string() + ") failed", bind_err);
    return std::nullopt;
  }
  if (::chmod(socket_path.c_str(), 0660) != 0 || ::listen(fd.get(), 16) != 0) {
    const int saved = errno;
    ::unlink(socket_path.c_str());
    (void)set_err(error, "chmod/listen failed", saved);
    return std::nullopt;
  }
  IpcServer srv;
  srv.fd_ = std::move(fd);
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
      std::string cmd, err;
      const std::string reply =
          recv_bounded(client.get(), kMaxRequestBytes, true, io_timeout_ms, cmd, err)
              ? handler(cmd)
              : std::string("ERR invalid or oversized request\n");
      (void)send_all(client.get(), reply, io_timeout_ms, err);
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
    if (!wait_fd(fd.get(), POLLOUT, timeout_ms, error))
      return std::nullopt;
    if (::getsockopt(fd.get(), SOL_SOCKET, SO_ERROR, &so_err, &so_len) != 0 || so_err != 0) {
      (void)set_err(error, "connect failed", so_err != 0 ? so_err : errno);
      return std::nullopt;
    }
  }
  std::string wire(command);
  wire.push_back('\n');
  std::string out;
  if (!send_all(fd.get(), wire, timeout_ms, error) ||
      !recv_bounded(fd.get(), kMaxResponseBytes, false, timeout_ms, out, error))
    return std::nullopt;
  return out;
}

} // namespace wattguard
