#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "wattguard/actuator.hpp"
#include "wattguard/cli.hpp"
#include "wattguard/config.hpp"
#include "wattguard/event_loop.hpp"
#include "wattguard/ipc.hpp"
#include "wattguard/policy.hpp"
#include "wattguard/version.hpp"

namespace {

bool load_active_config(const std::optional<std::filesystem::path> &path,
                        wattguard::PolicyConfig &out_cfg, std::string &out_err) {
  if (!path) {
    out_cfg = wattguard::PolicyConfig{};
    return true;
  }
  const wattguard::ConfigParseResult loaded = wattguard::load_config_file(*path);
  if (!loaded.config) {
    out_err = loaded.errors.empty() ? "invalid config file" : loaded.errors.front();
    return false;
  }
  out_cfg = *loaded.config;
  return true;
}

std::vector<wattguard::WorkloadClass> current_workloads() {
  std::vector<wattguard::WorkloadClass> out;
  for (const wattguard::WorkloadProcess &proc : wattguard::scan_proc_workloads())
    out.push_back(proc.workload);
  return out;
}

} // namespace

int main(int argc, char *argv[]) {
  std::signal(SIGPIPE, SIG_IGN);
  bool dry_run = false;
  std::optional<std::filesystem::path> config_path;
  std::optional<std::filesystem::path> socket_path;
  std::chrono::milliseconds interval = wattguard::kDefaultWatchInterval;

  for (int i = 1; i < argc; ++i) {
    if (!argv[i]) {
    } else if (const std::string_view a(argv[i]); a == "--help" || a == "-h") {
      std::cout << "Usage: wattguardd [--config <path>] [--socket <path>] [--interval <ms|s>] "
                   "[--dry-run] [--version]\n";
      std::cout.flush();
      return EXIT_SUCCESS;
    } else if (a == "--version" || a == "-V") {
      std::cout << "wattguardd " << wattguard::version() << '\n';
      std::cout.flush();
      return EXIT_SUCCESS;
    } else if (a == "--dry-run") {
      dry_run = true;
    } else if ((a == "--config" || a == "-c") && i + 1 < argc && argv[i + 1] != nullptr &&
               argv[i + 1][0] != '\0') {
      config_path = std::filesystem::path(argv[++i]);
    } else if ((a == "--socket" || a == "-s") && i + 1 < argc && argv[i + 1] != nullptr &&
               argv[i + 1][0] != '\0') {
      socket_path = std::filesystem::path(argv[++i]);
    } else if ((a == "--interval" || a == "-i") && i + 1 < argc && argv[i + 1] != nullptr) {
      const std::optional<std::chrono::milliseconds> parsed =
          wattguard::parse_interval_ms(argv[++i]);
      if (!parsed) {
        std::cerr << "wattguardd: invalid interval\n";
        return EXIT_FAILURE;
      }
      interval = *parsed;
    } else {
      std::cerr << "wattguardd: invalid or incomplete option: " << a << '\n';
      return EXIT_FAILURE;
    }
  }

  const std::optional<std::filesystem::path> active_config_path =
      config_path ? config_path : wattguard::find_default_config_path();
  wattguard::PolicyConfig cfg;
  std::string err;
  if (!load_active_config(active_config_path, cfg, err)) {
    std::cerr << "wattguardd: config error: " << err << '\n';
    return EXIT_FAILURE;
  }

  const std::filesystem::path sock = socket_path ? *socket_path : wattguard::default_socket_path();
  std::optional<wattguard::IpcServer> server = wattguard::IpcServer::listen(sock, err);
  if (!server) {
    std::cerr << "wattguardd: " << err << '\n';
    return EXIT_FAILURE;
  }

  wattguard::PowerProfileActuator power_act(wattguard::make_sdbus_power_profile_backend(), dry_run);
  wattguard::CgroupActuator cgroup_act("/sys/fs/cgroup", dry_run);
  wattguard::RollbackGuard guard;
  guard.add(power_act);
  guard.add(cgroup_act);

  wattguard::PolicyState state;
  wattguard::SystemTelemetry last_tel;
  wattguard::PolicyDecision last_dec;
  auto step = [&]() {
    last_tel = wattguard::read_system_telemetry();
    last_dec = wattguard::evaluate_policy(cfg, last_tel, current_workloads(), state,
                                          std::chrono::steady_clock::now());
    state = last_dec.next_state;
    if (const wattguard::ActuatorResult r = power_act.apply(last_dec); !r.ok)
      std::cerr << "wattguardd: power-profile warning: " << r.error << '\n';
    if (const wattguard::ActuatorResult r = cgroup_act.apply(last_dec); !r.ok)
      std::cerr << "wattguardd: cgroup warning: " << r.error << '\n';
  };
  step();

  wattguard::EventLoopConfig loop_cfg;
  loop_cfg.fallback_interval = interval;
  loop_cfg.extra_fd = server->fd();
  std::optional<wattguard::EventLoop> loop = wattguard::EventLoop::create(loop_cfg);
  if (!loop) {
    std::cerr << "wattguardd: failed to initialize event loop\n";
    return EXIT_FAILURE;
  }

  const int rc = loop->run([&](const wattguard::ReactorEvent &ev) {
    if (ev.source == wattguard::EventSource::Ipc) {
      server->accept_and_handle([&](std::string_view cmd) -> std::string {
        if (cmd == "status")
          return wattguard::format_telemetry_text(last_tel);
        if (cmd == "status --json")
          return wattguard::format_telemetry_json(last_tel);
        if (cmd == "explain")
          return wattguard::format_policy_explain_text(last_dec);
        if (cmd == "explain --json")
          return wattguard::format_policy_explain_json(last_dec);
        if (cmd == "reload") {
          wattguard::PolicyConfig next_cfg;
          std::string reload_err;
          if (!load_active_config(active_config_path, next_cfg, reload_err)) {
            for (char &ch : reload_err)
              if (ch == '\r' || ch == '\n')
                ch = ' ';
            return "ERR " + reload_err + "\n";
          }
          cfg = std::move(next_cfg);
          step();
          return "OK reloaded\n";
        }
        return "ERR unknown command\n";
      });
    } else {
      step();
    }
    return true;
  });
  return rc == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
