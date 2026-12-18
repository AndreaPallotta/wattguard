#include "wattguard/cli.hpp"

#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iomanip>
#include <locale>
#include <sstream>
#include <string>
#include <string_view>

namespace wattguard {
namespace {

constexpr std::uint64_t kMaxWatchSeconds = 3600;

CliParseResult make_error(std::string message) {
  return CliParseResult{.options = std::nullopt, .error = std::move(message)};
}

CliParseResult make_ok(CliOptions options) {
  return CliParseResult{.options = std::move(options), .error = {}};
}

CliParseResult make_cmd(CliCommand cmd) {
  CliOptions opts;
  opts.command = cmd;
  return make_ok(std::move(opts));
}

bool try_parse_interval(std::string_view raw_val, CliOptions &opts, std::string &error) {
  const auto parsed = parse_interval_ms(raw_val);
  if (!parsed.has_value()) {
    error =
        "invalid interval '" + std::string(raw_val) + "' (expected <100..3600000>ms or <1..3600>s)";
    return false;
  }
  opts.interval = *parsed;
  return true;
}

bool parse_socket_opt(std::span<const std::string_view> rest, std::size_t &i,
                      std::optional<std::filesystem::path> &out, std::string &error) {
  const std::string_view a = rest[i];
  if (a == "--socket" || a == "-s") {
    if (i + 1 >= rest.size() || rest[i + 1].empty()) {
      error = "missing path for " + std::string(a);
      return false;
    }
    out = std::filesystem::path(rest[++i]);
    return true;
  }
  if (a.starts_with("--socket=")) {
    const auto val = a.substr(9);
    if (val.empty()) {
      error = "missing path for --socket=";
      return false;
    }
    out = std::filesystem::path(val);
    return true;
  }
  return false;
}

CliParseResult parse_status_args(std::span<const std::string_view> rest) {
  CliOptions opts;
  opts.command = CliCommand::Status;
  std::string err;
  for (std::size_t i = 0; i < rest.size(); ++i) {
    const std::string_view arg = rest[i];
    if (arg == "--json") {
      opts.json = true;
    } else if (arg == "--help" || arg == "-h") {
      return make_cmd(CliCommand::Help);
    } else if (arg == "--socket" || arg == "-s" || arg.starts_with("--socket=")) {
      if (!parse_socket_opt(rest, i, opts.socket_path, err))
        return make_error(std::move(err));
    } else {
      return make_error("unknown option for 'status': " + std::string(arg));
    }
  }
  return make_ok(std::move(opts));
}

CliParseResult parse_watch_args(std::span<const std::string_view> rest) {
  CliOptions opts;
  opts.command = CliCommand::Watch;
  std::string err;

  for (std::size_t i = 0; i < rest.size(); ++i) {
    const std::string_view arg = rest[i];
    if (arg == "--json") {
      opts.json = true;
    } else if (arg == "--help" || arg == "-h") {
      return make_cmd(CliCommand::Help);
    } else if (arg == "--interval" || arg == "-i") {
      if (i + 1 >= rest.size()) {
        return make_error("missing value for " + std::string(arg));
      }
      if (!try_parse_interval(rest[++i], opts, err)) {
        return make_error(std::move(err));
      }
    } else if (arg.starts_with("--interval=")) {
      if (!try_parse_interval(arg.substr(std::string_view("--interval=").size()), opts, err)) {
        return make_error(std::move(err));
      }
    } else {
      return make_error("unknown option for 'watch': " + std::string(arg));
    }
  }
  return make_ok(std::move(opts));
}

CliParseResult parse_explain_args(std::span<const std::string_view> rest, bool dry_run) {
  CliOptions opts;
  opts.command = CliCommand::Explain;
  opts.dry_run = dry_run;
  std::string err;
  for (std::size_t i = 0; i < rest.size(); ++i) {
    const std::string_view a = rest[i];
    if (a == "--json") {
      opts.json = true;
    } else if (a == "--help" || a == "-h") {
      return make_cmd(CliCommand::Help);
    } else if ((a == "--config" || a == "-c") && i + 1 < rest.size() && !rest[i + 1].empty()) {
      opts.config_path = std::filesystem::path(rest[++i]);
    } else if (a.starts_with("--config=") && a.size() > 9) {
      opts.config_path = std::filesystem::path(a.substr(9));
    } else if (a == "--socket" || a == "-s" || a.starts_with("--socket=")) {
      if (!parse_socket_opt(rest, i, opts.socket_path, err))
        return make_error(std::move(err));
    } else {
      return make_error("invalid option for 'explain': " + std::string(a));
    }
  }
  return make_ok(std::move(opts));
}

CliParseResult parse_reload_args(std::span<const std::string_view> rest) {
  CliOptions opts;
  opts.command = CliCommand::Reload;
  std::string err;
  for (std::size_t i = 0; i < rest.size(); ++i) {
    const std::string_view a = rest[i];
    if (a == "--help" || a == "-h")
      return make_cmd(CliCommand::Help);
    if (a == "--socket" || a == "-s" || a.starts_with("--socket=")) {
      if (!parse_socket_opt(rest, i, opts.socket_path, err))
        return make_error(std::move(err));
    } else {
      return make_error("unknown option for 'reload': " + std::string(a));
    }
  }
  return make_ok(std::move(opts));
}

void write_json_num(std::ostringstream &out, double value) {
  if (std::isfinite(value)) {
    out << value;
  } else {
    out << "null";
  }
}

void write_json_opt_bool(std::ostringstream &out, const std::optional<bool> &value) {
  if (!value.has_value()) {
    out << "null";
  } else {
    out << (*value ? "true" : "false");
  }
}

void write_json_psi_metric(std::ostringstream &out, const std::optional<PsiMetric> &metric) {
  if (!metric.has_value()) {
    out << "null";
    return;
  }
  out << "{\"avg10\":";
  write_json_num(out, metric->avg10);
  out << ",\"avg60\":";
  write_json_num(out, metric->avg60);
  out << ",\"avg300\":";
  write_json_num(out, metric->avg300);
  out << ",\"total_us\":" << metric->total_us << '}';
}

void write_json_psi_resource(std::ostringstream &out, const std::optional<PsiResource> &res) {
  if (!res.has_value()) {
    out << "null";
    return;
  }
  out << "{\"some\":";
  write_json_psi_metric(out, res->some);
  out << ",\"full\":";
  write_json_psi_metric(out, res->full);
  out << '}';
}

void append_text_psi_resource(std::ostringstream &out, std::string_view name,
                              const std::optional<PsiResource> &res) {
  out << "  " << std::left << std::setw(7) << name;
  if (!res.has_value() || !res->some.has_value()) {
    out << "n/a\n";
    return;
  }
  out << std::right << std::fixed << std::setprecision(2) << "some=" << res->some->avg10 << "/"
      << res->some->avg60 << "/" << res->some->avg300 << "% (total=" << res->some->total_us
      << "us)";
  if (res->full.has_value()) {
    out << "  full=" << res->full->avg10 << "/" << res->full->avg60 << "/" << res->full->avg300
        << "% (total=" << res->full->total_us << "us)";
  }
  out << '\n';
}

void append_json_char(std::string &out, char ch) {
  constexpr std::string_view kHex = "0123456789abcdef";
  const auto byte = static_cast<unsigned char>(ch);
  switch (byte) {
  case '"':
    out.append("\\\"");
    return;
  case '\\':
    out.append("\\\\");
    return;
  case '\b':
    out.append("\\b");
    return;
  case '\f':
    out.append("\\f");
    return;
  case '\n':
    out.append("\\n");
    return;
  case '\r':
    out.append("\\r");
    return;
  case '\t':
    out.append("\\t");
    return;
  default:
    if (byte < 0x20U) {
      out.append("\\u00");
      out.push_back(kHex[(byte >> 4U) & 0x0FU]);
      out.push_back(kHex[byte & 0x0FU]);
    } else {
      out.push_back(ch);
    }
    return;
  }
}

} // namespace

std::optional<std::chrono::milliseconds> parse_interval_ms(std::string_view text) noexcept {
  if (text.empty()) {
    return std::nullopt;
  }
  std::uint64_t multiplier = 0;
  std::string_view num_part;
  if (text.ends_with("ms")) {
    multiplier = 1;
    num_part = text.substr(0, text.size() - 2);
  } else if (text.ends_with('s')) {
    multiplier = 1000;
    num_part = text.substr(0, text.size() - 1);
  } else {
    return std::nullopt;
  }
  if (num_part.empty()) {
    return std::nullopt;
  }

  std::uint64_t value = 0;
  const char *const begin = num_part.data();
  const char *const end = begin + num_part.size();
  const auto [ptr, ec] = std::from_chars(begin, end, value);
  if (ec != std::errc{} || ptr != end || (multiplier == 1000 && value > kMaxWatchSeconds)) {
    return std::nullopt;
  }
  const std::uint64_t total_ms = value * multiplier;
  if (total_ms < static_cast<std::uint64_t>(kMinWatchInterval.count()) ||
      total_ms > static_cast<std::uint64_t>(kMaxWatchInterval.count())) {
    return std::nullopt;
  }
  return std::chrono::milliseconds{static_cast<std::int64_t>(total_ms)};
}

CliParseResult parse_cli_args(std::span<const std::string_view> args) {
  if (args.empty()) {
    return make_cmd(CliCommand::Help);
  }
  const std::string_view cmd = args[0];
  if (cmd == "--help" || cmd == "-h") {
    if (args.size() > 1) {
      return make_error("unexpected argument after " + std::string(cmd) + ": " +
                        std::string(args[1]));
    }
    return make_cmd(CliCommand::Help);
  }
  if (cmd == "--version" || cmd == "-V") {
    if (args.size() > 1) {
      return make_error("unexpected argument after " + std::string(cmd) + ": " +
                        std::string(args[1]));
    }
    return make_cmd(CliCommand::Version);
  }
  const auto rest = args.subspan(1);
  if (cmd == "status") {
    return parse_status_args(rest);
  }
  if (cmd == "watch") {
    return parse_watch_args(rest);
  }
  if (cmd == "explain") {
    return parse_explain_args(rest, false);
  }
  if (cmd == "--dry-run") {
    return parse_explain_args(rest, true);
  }
  if (cmd == "reload") {
    return parse_reload_args(rest);
  }
  return make_error("unknown command or option: " + std::string(cmd));
}

SystemTelemetry read_system_telemetry(const std::filesystem::path &power_root,
                                      const std::filesystem::path &hwmon_root,
                                      const std::filesystem::path &thermal_root,
                                      const std::filesystem::path &psi_root) {
  return SystemTelemetry{
      .power = read_power_snapshot(power_root),
      .thermal = read_thermal_snapshot(hwmon_root, thermal_root),
      .psi = read_psi_snapshot(psi_root),
  };
}

std::string escape_json_string(std::string_view input) {
  std::string out;
  out.reserve(input.size() + 2);
  out.push_back('"');
  for (const char ch : input) {
    append_json_char(out, ch);
  }
  out.push_back('"');
  return out;
}

std::string format_telemetry_json(const SystemTelemetry &telemetry) {
  std::ostringstream out;
  out.imbue(std::locale::classic());
  out << std::setprecision(6) << "{\"power\":{\"ac_online\":";
  write_json_opt_bool(out, telemetry.power.ac_online);
  out << ",\"ac_adapters\":[";
  for (std::size_t i = 0; i < telemetry.power.ac_adapters.size(); ++i) {
    if (i > 0) {
      out << ',';
    }
    const auto &a = telemetry.power.ac_adapters[i];
    out << "{\"name\":" << escape_json_string(a.name) << ",\"online\":";
    write_json_opt_bool(out, a.online);
    out << '}';
  }
  out << "],\"batteries\":[";
  for (std::size_t i = 0; i < telemetry.power.batteries.size(); ++i) {
    if (i > 0) {
      out << ',';
    }
    const auto &b = telemetry.power.batteries[i];
    out << "{\"name\":" << escape_json_string(b.name)
        << ",\"status\":" << escape_json_string(to_string(b.status)) << ",\"capacity_percent\":";
    if (b.capacity_percent.has_value()) {
      out << *b.capacity_percent;
    } else {
      out << "null";
    }
    out << ",\"power_watts\":";
    if (b.power_watts.has_value()) {
      write_json_num(out, *b.power_watts);
    } else {
      out << "null";
    }
    out << '}';
  }
  out << "]},\"thermal\":{\"sensors\":[";
  for (std::size_t i = 0; i < telemetry.thermal.sensors.size(); ++i) {
    if (i > 0) {
      out << ',';
    }
    const auto &s = telemetry.thermal.sensors[i];
    out << "{\"source\":" << escape_json_string(to_string(s.source))
        << ",\"device\":" << escape_json_string(s.device) << ",\"label\":";
    if (s.label.has_value()) {
      out << escape_json_string(*s.label);
    } else {
      out << "null";
    }
    out << ",\"channel\":" << escape_json_string(s.channel) << ",\"temperature_c\":";
    write_json_num(out, s.temperature_c);
    out << '}';
  }
  out << "]},\"psi\":{\"cpu\":";
  write_json_psi_resource(out, telemetry.psi.cpu);
  out << ",\"memory\":";
  write_json_psi_resource(out, telemetry.psi.memory);
  out << ",\"io\":";
  write_json_psi_resource(out, telemetry.psi.io);
  out << "}}\n";
  return out.str();
}

std::string format_telemetry_text(const SystemTelemetry &telemetry) {
  std::ostringstream out;
  out.imbue(std::locale::classic());
  out << "Power:\n  AC: "
      << (!telemetry.power.ac_online.has_value()
              ? "n/a"
              : (*telemetry.power.ac_online ? "online" : "offline"))
      << '\n';
  if (telemetry.power.batteries.empty()) {
    out << "  Batteries: (none)\n";
  } else {
    for (const auto &b : telemetry.power.batteries) {
      out << "  " << b.name << ": " << to_string(b.status);
      if (b.capacity_percent.has_value()) {
        out << ", " << *b.capacity_percent << '%';
      }
      if (b.power_watts.has_value()) {
        out << ", " << std::fixed << std::setprecision(2) << *b.power_watts << " W";
      }
      out << '\n';
    }
  }
  out << "Thermal:\n";
  if (telemetry.thermal.sensors.empty()) {
    out << "  (none)\n";
  } else {
    for (const auto &s : telemetry.thermal.sensors) {
      out << "  " << s.device << '/' << s.channel;
      if (s.label.has_value()) {
        out << " (" << *s.label << ')';
      }
      out << ": " << std::fixed << std::setprecision(1) << s.temperature_c << " C\n";
    }
  }
  out << "PSI (avg10/avg60/avg300):\n";
  append_text_psi_resource(out, "cpu", telemetry.psi.cpu);
  append_text_psi_resource(out, "memory", telemetry.psi.memory);
  append_text_psi_resource(out, "io", telemetry.psi.io);
  return out.str();
}

std::string format_help(std::string_view program_name) {
  std::ostringstream out;
  out << "Usage:\n"
      << "  " << program_name << " status [--socket <path>] [--json]\n"
      << "  " << program_name << " watch [--interval <ms|s>] [--json]\n"
      << "  " << program_name << " explain [--config <path>] [--socket <path>] [--json]\n"
      << "  " << program_name << " reload [--socket <path>]\n"
      << "  " << program_name << " --dry-run [--config <path>] [--json]\n"
      << "  " << program_name << " --help | -h\n"
      << "  " << program_name << " --version | -V\n\n"
      << "Commands:\n  status    Print telemetry snapshot (via daemon or local)\n"
      << "  watch     Continuously refresh telemetry\n"
      << "  explain   Dry-run policy evaluation\n"
      << "  reload    Ask wattguardd to reload policy config\n\n"
      << "Options:\n  --json                  Output JSON\n"
      << "  -c, --config <path>     Policy TOML path\n"
      << "  -s, --socket <path>     Daemon Unix socket path\n"
      << "  --dry-run               Alias for explain\n"
      << "  -i, --interval <ms|s>   Refresh interval (100ms..3600s)\n"
      << "  -h, --help              Show help\n  -V, --version           Show version\n";
  return out.str();
}

} // namespace wattguard
