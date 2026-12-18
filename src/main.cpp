#include <unistd.h>

#include <csignal>
#include <cstdlib>
#include <iostream>
#include <string_view>
#include <vector>

#include "wattguard/cli.hpp"
#include "wattguard/config.hpp"
#include "wattguard/event_loop.hpp"
#include "wattguard/policy.hpp"
#include "wattguard/version.hpp"

namespace {

bool emit_snapshot(bool json, bool use_ansi_clear) {
  if (use_ansi_clear) {
    std::cout << "\033[2J\033[H";
  }
  const auto telemetry = wattguard::read_system_telemetry();
  std::cout << (json ? wattguard::format_telemetry_json(telemetry)
                     : wattguard::format_telemetry_text(telemetry));
  std::cout.flush();
  return static_cast<bool>(std::cout);
}

int run_watch(const wattguard::CliOptions &options) {
  std::signal(SIGPIPE, SIG_IGN);
  wattguard::EventLoopConfig cfg;
  cfg.fallback_interval = options.interval;
  auto loop = wattguard::EventLoop::create(cfg);
  if (!loop.has_value()) {
    std::cerr << "wattguard: failed to initialize epoll event loop\n";
    return EXIT_FAILURE;
  }
  for (const auto &w : loop->warnings()) {
    std::cerr << w << '\n';
  }
  const bool use_ansi_clear = !options.json && (::isatty(STDOUT_FILENO) == 1);
  if (!emit_snapshot(options.json, use_ansi_clear)) {
    return EXIT_FAILURE;
  }
  bool write_failed = false;
  const int rc = loop->run([&](const wattguard::ReactorEvent & /*ev*/) {
    if (!emit_snapshot(options.json, use_ansi_clear)) {
      write_failed = true;
      return false;
    }
    return true;
  });
  return (write_failed || rc != 0) ? EXIT_FAILURE : EXIT_SUCCESS;
}

int run_explain(const wattguard::CliOptions &options) {
  wattguard::PolicyConfig cfg;
  const auto p = options.config_path ? options.config_path : wattguard::find_default_config_path();
  if (p) {
    const auto loaded = wattguard::load_config_file(*p);
    if (!loaded.config) {
      for (const auto &err : loaded.errors)
        std::cerr << "wattguard: config error: " << err << '\n';
      return EXIT_FAILURE;
    }
    cfg = *loaded.config;
  }
  std::vector<wattguard::WorkloadClass> workloads;
  for (const auto &proc : wattguard::scan_proc_workloads())
    workloads.push_back(proc.workload);
  const auto d = wattguard::evaluate_policy(cfg, wattguard::read_system_telemetry(), workloads, {},
                                            std::chrono::steady_clock::now());
  std::cout << (options.json ? wattguard::format_policy_explain_json(d)
                             : wattguard::format_policy_explain_text(d));
  std::cout.flush();
  return static_cast<bool>(std::cout) ? EXIT_SUCCESS : EXIT_FAILURE;
}

} // namespace

int main(int argc, char *argv[]) {
  std::vector<std::string_view> args;
  if (argc > 1) {
    args.reserve(static_cast<std::size_t>(argc - 1));
    for (int i = 1; i < argc; ++i) {
      if (argv[i] != nullptr) {
        args.emplace_back(argv[i]);
      }
    }
  }

  const auto parsed = wattguard::parse_cli_args(args);
  if (!parsed.options.has_value()) {
    std::cerr << "wattguard: " << parsed.error << "\nRun 'wattguard --help' for usage.\n";
    return EXIT_FAILURE;
  }

  const auto &options = *parsed.options;
  switch (options.command) {
  case wattguard::CliCommand::Help:
    std::cout << wattguard::format_help();
    return EXIT_SUCCESS;
  case wattguard::CliCommand::Version:
    std::cout << "wattguard " << wattguard::version() << '\n';
    return EXIT_SUCCESS;
  case wattguard::CliCommand::Status: {
    const auto telemetry = wattguard::read_system_telemetry();
    if (options.json) {
      std::cout << wattguard::format_telemetry_json(telemetry);
    } else {
      std::cout << wattguard::format_telemetry_text(telemetry);
    }
    return EXIT_SUCCESS;
  }
  case wattguard::CliCommand::Watch:
    return run_watch(options);
  case wattguard::CliCommand::Explain:
    return run_explain(options);
  }
  return EXIT_FAILURE;
}
