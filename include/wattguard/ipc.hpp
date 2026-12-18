#pragma once

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include "wattguard/fd.hpp"

namespace wattguard {

[[nodiscard]] std::filesystem::path default_socket_path();

class IpcServer {
public:
  IpcServer() = default;
  IpcServer(const IpcServer &) = delete;
  IpcServer &operator=(const IpcServer &) = delete;
  IpcServer(IpcServer &&other) noexcept;
  IpcServer &operator=(IpcServer &&other) noexcept;
  ~IpcServer();

  [[nodiscard]] static std::optional<IpcServer> listen(const std::filesystem::path &socket_path,
                                                       std::string &error);

  [[nodiscard]] int fd() const noexcept {
    return fd_.get();
  }
  [[nodiscard]] const std::filesystem::path &socket_path() const noexcept {
    return socket_path_;
  }

  void accept_and_handle(const std::function<std::string(std::string_view)> &handler,
                         int io_timeout_ms = 200);

private:
  void cleanup() noexcept;

  UniqueFd fd_;
  UniqueFd dir_fd_;
  std::string leaf_;
  std::filesystem::path socket_path_;
};

[[nodiscard]] std::optional<std::string> ipc_request(const std::filesystem::path &socket_path,
                                                     std::string_view command, std::string &error,
                                                     int timeout_ms = 1000);

} // namespace wattguard
