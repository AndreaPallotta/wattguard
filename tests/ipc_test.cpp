#include "wattguard/cli.hpp"
#include "wattguard/ipc.hpp"

#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>

namespace {
int g_fail = 0;
#define WG_CHECK(c)                                                                                \
  do {                                                                                             \
    if (!(c)) {                                                                                    \
      std::cerr << "FAIL ipc_test:" << __LINE__ << '\n';                                           \
      ++g_fail;                                                                                    \
    }                                                                                              \
  } while (false)

bool wait_for_file(const std::filesystem::path &p, int timeout_ms) {
  for (int elapsed = 0; elapsed < timeout_ms; elapsed += 20) {
    std::error_code ec;
    if (std::filesystem::exists(p, ec))
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return false;
}
} // namespace

int main() {
  const auto tmp = std::filesystem::temp_directory_path() / ("wg_ipc_" + std::to_string(getpid()));
  std::filesystem::create_directories(tmp);
  ::chmod(tmp.c_str(), 0700);
  const auto sock = tmp / "unit.sock";
  std::string err;
  {
    auto srv = wattguard::IpcServer::listen(sock, err);
    WG_CHECK(srv.has_value());
    std::thread client_t([&]() {
      std::string cerr;
      const auto r = wattguard::ipc_request(sock, "ping", cerr);
      WG_CHECK(r && *r == "pong:ping\n");
      const auto bad = wattguard::ipc_request(sock, "bad\ncmd", cerr);
      WG_CHECK(!bad.has_value());
    });
    struct pollfd pfd{srv->fd(), POLLIN, 0};
    WG_CHECK(::poll(&pfd, 1, 1000) == 1);
    srv->accept_and_handle([](std::string_view cmd) { return "pong:" + std::string(cmd) + "\n"; });
    client_t.join();
  }
  std::error_code ec;
  WG_CHECK(!std::filesystem::exists(sock, ec));

  const auto not_sock = tmp / "regular.txt";
  std::ofstream(not_sock) << "keep";
  WG_CHECK(!wattguard::IpcServer::listen(not_sock, err).has_value());

  const std::array<std::string_view, 3> rargs{"reload", "--socket", "/tmp/x.sock"};
  const auto pr = wattguard::parse_cli_args(rargs);
  WG_CHECK(pr.options && pr.options->command == wattguard::CliCommand::Reload &&
           pr.options->socket_path == std::filesystem::path("/tmp/x.sock"));

  const auto dsock = tmp / "daemon.sock";
  const auto cfg = tmp / "cfg.toml";
  std::ofstream(cfg) << "[[rules]]\nname=\"r\"\nmin_temp_c=100\npower_profile=\"power-saver\"\n";
  ::chmod(cfg.c_str(), 0644);
  const bool have_daemon = std::filesystem::exists("./wattguardd", ec);
  WG_CHECK(have_daemon);
  if (have_daemon) {
    const pid_t pid = ::fork();
    if (pid == 0) {
      ::execl("./wattguardd", "wattguardd", "--dry-run", "--socket", dsock.c_str(), "--config",
              cfg.c_str(), nullptr);
      ::_exit(127);
    }
    WG_CHECK(pid > 0 && wait_for_file(dsock, 2000));
    const auto st_json = wattguard::ipc_request(dsock, "status --json", err);
    const auto ex_json = wattguard::ipc_request(dsock, "explain --json", err);
    const auto rel = wattguard::ipc_request(dsock, "reload", err);
    WG_CHECK(st_json && st_json->find("\"power\"") != std::string::npos && ex_json &&
             ex_json->find("\"power_profile\"") != std::string::npos && rel &&
             *rel == "OK reloaded\n");
    ::kill(pid, SIGTERM);
    int status = 0;
    WG_CHECK(::waitpid(pid, &status, 0) == pid && (status & 0x7f) == 0 &&
             ((status >> 8) & 0xff) == 0);
    WG_CHECK(!std::filesystem::exists(dsock, ec));
  }

  std::filesystem::remove_all(tmp, ec);
  return g_fail > 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}
