#include <unistd.h>

#include <csignal>
#include <cstdlib>
#include <ctime>
#include <iostream>
#include <string_view>
#include <vector>

#include "wattguard/cli.hpp"
#include "wattguard/version.hpp"

namespace {

volatile sig_atomic_t g_stop_requested = 0;

extern "C" void handle_shutdown_signal(int /*signal_number*/) {
  g_stop_requested = 1;
}

bool install_signal_handlers() noexcept {
  struct sigaction sa{};
  sa.sa_handler = handle_shutdown_signal;
  ::sigemptyset(&sa.sa_mask);
  sa.sa_flags = 0;

  return ::sigaction(SIGINT, &sa, nullptr) == 0 && ::sigaction(SIGTERM, &sa, nullptr) == 0;
}

void sleep_interval(std::chrono::milliseconds interval) noexcept {
  const auto total_ms = interval.count();
  struct timespec req{};
  req.tv_sec = static_cast<time_t>(total_ms / 1000);
  req.tv_nsec = static_cast<long>((total_ms % 1000) * 1'000'000);
  ::nanosleep(&req, nullptr);
}

int run_watch(const wattguard::CliOptions &options) {
  if (!install_signal_handlers()) {
    std::cerr << "wattguard: failed to install signal handlers\n";
    return EXIT_FAILURE;
  }

  const bool use_ansi_clear = !options.json && (::isatty(STDOUT_FILENO) == 1);
  while (g_stop_requested == 0) {
    if (use_ansi_clear) {
      std::cout << "\033[2J\033[H";
    }
    const auto telemetry = wattguard::read_system_telemetry();
    if (options.json) {
      std::cout << wattguard::format_telemetry_json(telemetry);
    } else {
      std::cout << wattguard::format_telemetry_text(telemetry);
    }
    std::cout.flush();

    if (g_stop_requested == 0) {
      sleep_interval(options.interval);
    }
  }
  return EXIT_SUCCESS;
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
  }
  return EXIT_FAILURE;
}
