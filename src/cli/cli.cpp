#include "cli/cli.hpp"

#include "core/domain.hpp"
#include "core/metrics.hpp"
#include "core/parse.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace speedtest {

static constexpr std::size_t MIN_PINGS = 1;
static constexpr std::size_t MAX_PINGS = 50;
static constexpr std::size_t MIN_STREAMS = 1;
static constexpr std::size_t MAX_STREAMS = 8;
static constexpr std::size_t MIN_DURATION_SECONDS = 1;
static constexpr std::size_t MAX_DURATION_SECONDS = 60;
static constexpr std::size_t MIN_REPEAT_SECONDS = 5;
static constexpr std::size_t MAX_REPEAT_SECONDS = 86'400;
static constexpr std::size_t DEFAULT_WATCH_INTERVAL_SECONDS = 60;
static constexpr std::size_t MIN_HISTORY_LIMIT = 1;
static constexpr std::size_t MAX_HISTORY_LIMIT = 500;
static constexpr std::size_t QUICK_PING_COUNT = 5;
static constexpr std::size_t QUICK_STREAM_COUNT = 2;
static constexpr std::int64_t QUICK_DURATION_SECONDS = 4;

static constexpr std::array<std::string_view, 10> CLI_SPINNER_FRAMES = {
    "⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏",
};
static constexpr double PERCENT_SCALE = 100.0;
static constexpr std::size_t CLI_BAR_WIDTH = 22;
static constexpr std::size_t UTF8_BLOCK_BYTES = 3;
static constexpr unsigned char ASCII_CTL_LIMIT = 0x20U;
static constexpr unsigned char ASCII_DEL = 0x7fU;

[[nodiscard]] static auto
parse_bounded_size(std::string_view text, std::string_view name, std::size_t min_val, std::size_t max_val)
    -> Result<std::size_t> {
    std::size_t value = 0;
    const auto* begin = std::to_address(text.begin());
    const auto* end = std::to_address(text.end());
    const auto [ptr, err_code] = std::from_chars(begin, end, value);
    if (err_code != std::errc{} || ptr != end) {
        return std::unexpected(AppError{
            .m_kind = ErrorKind::InvalidArgument,
            .m_message =
                std::format("Invalid value '{}' for {} (expected integer in [{}, {}])", text, name, min_val, max_val),
        });
    }
    if (value < min_val || value > max_val) {
        return std::unexpected(AppError{
            .m_kind = ErrorKind::InvalidArgument,
            .m_message = std::format("Value {} for {} is out of range [{}, {}]", value, name, min_val, max_val),
        });
    }
    return value;
}

[[nodiscard]] static auto take_value(std::span<const std::string_view> args, std::size_t& idx, std::string_view flag)
    -> Result<std::string_view> {
    if (idx + 1 >= args.size()) {
        return std::unexpected(AppError{
            .m_kind = ErrorKind::InvalidArgument,
            .m_message = std::format("Missing value for option {}", flag),
        });
    }
    ++idx;
    return args.subspan(idx, 1).front();
}

namespace {
struct CliParseState {
    CliOptions m_options;
    bool m_saw_mode = false;
    bool m_saw_ip = false;
    bool m_saw_pings = false;
    bool m_saw_streams = false;
    bool m_saw_duration = false;
    bool m_stop = false;
};

struct OptionFlag {
    std::string_view m_name;
};
} // namespace

[[nodiscard]] static auto has_ctl_chars(std::string_view text) noexcept -> bool {
    return std::ranges::any_of(text, [](char chr) -> bool {
        const auto code = static_cast<unsigned char>(chr);
        return code < ASCII_CTL_LIMIT || code == ASCII_DEL;
    });
}

[[nodiscard]] static auto set_ip_version(CliParseState& state, IpVersion version) -> Result<void> {
    if (state.m_saw_ip && state.m_options.m_config.m_ip_version != version) {
        return std::unexpected(AppError{
            .m_kind = ErrorKind::InvalidArgument,
            .m_message = "Options --ipv4 (-4) and --ipv6 (-6) are mutually exclusive",
        });
    }
    state.m_options.m_config.m_ip_version = version;
    state.m_saw_ip = true;
    return {};
}

[[nodiscard]] static auto set_cli_mode(CliParseState& state, OutputMode mode) -> Result<void> {
    if (mode == OutputMode::Help || mode == OutputMode::Version) {
        state.m_options.m_mode = mode;
        state.m_stop = true;
        return {};
    }
    if (state.m_saw_mode && state.m_options.m_mode != mode) {
        return std::unexpected(AppError{
            .m_kind = ErrorKind::InvalidArgument,
            .m_message = "Options --cli, --tui, --json, --csv, and --quiet are mutually exclusive",
        });
    }
    state.m_options.m_mode = mode;
    state.m_saw_mode = true;
    return {};
}

[[nodiscard]] static auto validate_token(std::string_view value, OptionFlag flag) -> Result<std::string> {
    if (value.empty() || has_ctl_chars(value) || value.contains(' ')) {
        return std::unexpected(AppError{
            .m_kind = ErrorKind::InvalidArgument,
            .m_message =
                std::format("Invalid {} value (must be non-empty without whitespace or control chars)", flag.m_name),
        });
    }
    return std::string{value};
}

[[nodiscard]] static auto validate_header(std::string_view value) -> Result<std::string> {
    if (value.empty() || has_ctl_chars(value) || !value.contains(':')) {
        return std::unexpected(AppError{
            .m_kind = ErrorKind::InvalidArgument,
            .m_message = "Invalid --header value (expected 'Name: Value')",
        });
    }
    return std::string{value};
}

[[nodiscard]] static auto parse_non_negative_double(std::string_view text, OptionFlag flag) -> Result<double> {
    double value = 0.0;
    const auto* begin = std::to_address(text.begin());
    const auto* end = std::to_address(text.end());
    const auto [ptr, err_code] = std::from_chars(begin, end, value);
    if (err_code != std::errc{} || ptr != end || !std::isfinite(value) || value < 0.0) {
        return std::unexpected(AppError{
            .m_kind = ErrorKind::InvalidArgument,
            .m_message = std::format("Invalid value '{}' for {} (expected non-negative number)", text, flag.m_name),
        });
    }
    return value;
}

[[nodiscard]] static auto parse_unit(std::string_view text) -> Result<SpeedUnit> {
    if (text == "auto") {
        return SpeedUnit::Auto;
    }
    if (text == "mbps" || text == "Mbps") {
        return SpeedUnit::Mbps;
    }
    if (text == "mbs" || text == "MB/s" || text == "MBps") {
        return SpeedUnit::MBps;
    }
    return std::unexpected(AppError{
        .m_kind = ErrorKind::InvalidArgument,
        .m_message = std::format("Invalid --units value '{}' (expected auto, mbps, or mbs)", text),
    });
}

[[nodiscard]] static auto parse_backend(std::string_view text) -> Result<BackendKind> {
    if (text == "cloudflare") {
        return BackendKind::Cloudflare;
    }
    if (text == "librespeed") {
        return BackendKind::LibreSpeed;
    }
    if (text == "generic") {
        return BackendKind::Generic;
    }
    return std::unexpected(AppError{
        .m_kind = ErrorKind::InvalidArgument,
        .m_message = std::format("Invalid --backend value '{}' (expected cloudflare, librespeed, or generic)", text),
    });
}

[[nodiscard]] static auto parse_extended_value_option(std::string_view arg,
                                                      std::span<const std::string_view> args,
                                                      std::size_t& idx,
                                                      CliParseState& state) -> Result<void> {
    if (arg == "--backend") {
        return take_value(args, idx, arg).and_then(parse_backend).transform([&](BackendKind backend) -> void {
            state.m_options.m_config.m_backend = backend;
        });
    }
    if (arg == "--units") {
        return take_value(args, idx, arg).and_then(parse_unit).transform([&](SpeedUnit unit) -> void {
            state.m_options.m_unit = unit;
        });
    }
    if (arg == "-o" || arg == "--output") {
        return take_value(args, idx, arg)
            .and_then([](std::string_view val) -> Result<std::string> {
                if (val.empty() || has_ctl_chars(val)) {
                    return std::unexpected(AppError{
                        .m_kind = ErrorKind::InvalidArgument,
                        .m_message = "Invalid --output path",
                    });
                }
                return std::string{val};
            })
            .transform([&](std::string path) -> void { state.m_options.m_output_path = std::move(path); });
    }
    if (arg == "--repeat") {
        return take_value(args, idx, arg)
            .and_then([](std::string_view val) -> Result<std::size_t> {
                return parse_bounded_size(val, "--repeat", MIN_REPEAT_SECONDS, MAX_REPEAT_SECONDS);
            })
            .transform([&](std::size_t secs) -> void { state.m_options.m_repeat_interval_s = secs; });
    }
    if (arg == "--min-download") {
        return take_value(args, idx, arg)
            .and_then([](std::string_view val) -> Result<double> {
                return parse_non_negative_double(val, OptionFlag{"--min-download"});
            })
            .transform([&](double val) -> void { state.m_options.m_min_download_mbps = val; });
    }
    if (arg == "--min-upload") {
        return take_value(args, idx, arg)
            .and_then([](std::string_view val) -> Result<double> {
                return parse_non_negative_double(val, OptionFlag{"--min-upload"});
            })
            .transform([&](double val) -> void { state.m_options.m_min_upload_mbps = val; });
    }
    if (arg == "--max-ping") {
        return take_value(args, idx, arg)
            .and_then([](std::string_view val) -> Result<double> {
                return parse_non_negative_double(val, OptionFlag{"--max-ping"});
            })
            .transform([&](double val) -> void { state.m_options.m_max_ping_ms = val; });
    }
    if (arg == "--history-limit") {
        return take_value(args, idx, arg)
            .and_then([](std::string_view val) -> Result<std::size_t> {
                return parse_bounded_size(val, "--history-limit", MIN_HISTORY_LIMIT, MAX_HISTORY_LIMIT);
            })
            .transform([&](std::size_t limit) -> void { state.m_options.m_history_limit = limit; });
    }
    return std::unexpected(AppError{
        .m_kind = ErrorKind::InvalidArgument,
        .m_message = std::format("Unknown option: '{}'. Use --help for usage.", arg),
    });
}

[[nodiscard]] static auto parse_cli_value_option(std::string_view arg,
                                                 std::span<const std::string_view> args,
                                                 std::size_t& idx,
                                                 CliParseState& state) -> Result<void> {
    if (arg == "--pings") {
        const auto parsed = take_value(args, idx, arg).and_then([](std::string_view val) -> Result<std::size_t> {
            return parse_bounded_size(val, "--pings", MIN_PINGS, MAX_PINGS);
        });
        if (!parsed) {
            return std::unexpected(parsed.error());
        }
        state.m_options.m_config.m_ping_count = *parsed;
        state.m_saw_pings = true;
        return {};
    }
    if (arg == "--streams") {
        const auto parsed = take_value(args, idx, arg).and_then([](std::string_view val) -> Result<std::size_t> {
            return parse_bounded_size(val, "--streams", MIN_STREAMS, MAX_STREAMS);
        });
        if (!parsed) {
            return std::unexpected(parsed.error());
        }
        state.m_options.m_config.m_stream_count = *parsed;
        state.m_saw_streams = true;
        return {};
    }
    if (arg == "--duration") {
        const auto parsed = take_value(args, idx, arg).and_then([](std::string_view val) -> Result<std::size_t> {
            return parse_bounded_size(val, "--duration", MIN_DURATION_SECONDS, MAX_DURATION_SECONDS);
        });
        if (!parsed) {
            return std::unexpected(parsed.error());
        }
        state.m_options.m_config.m_phase_duration = std::chrono::seconds{static_cast<std::int64_t>(*parsed)};
        state.m_saw_duration = true;
        return {};
    }
    if (arg == "--endpoint" || arg == "--server") {
        return take_value(args, idx, arg).and_then(validate_endpoint).transform([&](std::string url) -> void {
            state.m_options.m_config.m_endpoint = std::move(url);
        });
    }
    if (arg == "--proxy") {
        return take_value(args, idx, arg)
            .and_then(
                [](std::string_view val) -> Result<std::string> { return validate_token(val, OptionFlag{"--proxy"}); })
            .transform([&](std::string val) -> void { state.m_options.m_config.m_proxy = std::move(val); });
    }
    if (arg == "--interface") {
        return take_value(args, idx, arg)
            .and_then([](std::string_view val) -> Result<std::string> {
                return validate_token(val, OptionFlag{"--interface"});
            })
            .transform([&](std::string val) -> void { state.m_options.m_config.m_interface = std::move(val); });
    }
    if (arg == "--header") {
        return take_value(args, idx, arg).and_then(validate_header).transform([&](std::string val) -> void {
            state.m_options.m_config.m_headers.push_back(std::move(val));
        });
    }
    return parse_extended_value_option(arg, args, idx, state);
}

[[nodiscard]] static auto parse_phase_flag(std::string_view arg, CliParseState& state) -> std::optional<Result<void>> {
    if (arg == "-4" || arg == "--ipv4") {
        return set_ip_version(state, IpVersion::V4);
    }
    if (arg == "-6" || arg == "--ipv6") {
        return set_ip_version(state, IpVersion::V6);
    }
    if (arg == "--skip-latency") {
        state.m_options.m_config.m_run_latency = false;
        return Result<void>{};
    }
    if (arg == "--skip-download") {
        state.m_options.m_config.m_run_download = false;
        return Result<void>{};
    }
    if (arg == "--skip-upload") {
        state.m_options.m_config.m_run_upload = false;
        return Result<void>{};
    }
    if (arg == "--latency-only") {
        state.m_options.m_config.m_run_latency = true;
        state.m_options.m_config.m_run_download = false;
        state.m_options.m_config.m_run_upload = false;
        return Result<void>{};
    }
    return std::nullopt;
}

[[nodiscard]] static auto
parse_cli_arg(std::string_view arg, std::span<const std::string_view> args, std::size_t& idx, CliParseState& state)
    -> Result<void> {
    if (arg == "-h" || arg == "--help") {
        return set_cli_mode(state, OutputMode::Help);
    }
    if (arg == "-v" || arg == "--version") {
        return set_cli_mode(state, OutputMode::Version);
    }
    if (arg == "-t" || arg == "--tui") {
        return set_cli_mode(state, OutputMode::Tui);
    }
    if (arg == "--cli") {
        return set_cli_mode(state, OutputMode::Cli);
    }
    if (arg == "--json") {
        return set_cli_mode(state, OutputMode::Json);
    }
    if (arg == "--csv") {
        return set_cli_mode(state, OutputMode::Csv);
    }
    if (arg == "--quiet") {
        return set_cli_mode(state, OutputMode::Quiet);
    }
    if (arg == "--history" || arg == "history") {
        return set_cli_mode(state, OutputMode::History);
    }
    if (arg == "--no-history") {
        state.m_options.m_no_history = true;
        return {};
    }
    if (arg == "--watch") {
        if (state.m_options.m_repeat_interval_s == 0) {
            state.m_options.m_repeat_interval_s = DEFAULT_WATCH_INTERVAL_SECONDS;
        }
        return {};
    }
    if (arg == "--no-color") {
        state.m_options.m_color = ColorPolicy::Never;
        return {};
    }
    if (arg == "--color") {
        state.m_options.m_color = ColorPolicy::Always;
        return {};
    }
    if (arg == "--quick") {
        state.m_options.m_quick = true;
        return {};
    }
    if (auto handled = parse_phase_flag(arg, state)) {
        return *handled;
    }
    return parse_cli_value_option(arg, args, idx, state);
}

auto parse_cli(std::span<const std::string_view> args) -> Result<CliOptions> {
    CliParseState state{};
    for (std::size_t idx = 0; idx < args.size(); ++idx) {
        const auto arg = args.subspan(idx, 1).front();
        if (const auto res = parse_cli_arg(arg, args, idx, state); !res) {
            return std::unexpected(res.error());
        }
        if (state.m_stop) {
            if (!state.m_options.m_config.m_run_latency && !state.m_options.m_config.m_run_download &&
                !state.m_options.m_config.m_run_upload) {
                return std::unexpected(AppError{
                    .m_kind = ErrorKind::InvalidArgument,
                    .m_message = "At least one test phase (latency, download, or upload) must be enabled",
                });
            }

            return state.m_options;
        }
    }

    if (state.m_options.m_quick) {
        if (!state.m_saw_pings) {
            state.m_options.m_config.m_ping_count = QUICK_PING_COUNT;
        }
        if (!state.m_saw_streams) {
            state.m_options.m_config.m_stream_count = QUICK_STREAM_COUNT;
        }
        if (!state.m_saw_duration) {
            state.m_options.m_config.m_phase_duration = std::chrono::seconds{QUICK_DURATION_SECONDS};
        }
    }

    if (!state.m_options.m_config.m_run_latency && !state.m_options.m_config.m_run_download &&
        !state.m_options.m_config.m_run_upload) {
        return std::unexpected(AppError{
            .m_kind = ErrorKind::InvalidArgument,
            .m_message = "At least one test phase (latency, download, or upload) must be enabled",
        });
    }

    return state.m_options;
}

auto check_thresholds(const TestResult& result, const CliOptions& options) -> Result<void> {
    if (options.m_min_download_mbps) {
        if (!result.m_download || result.m_download->m_mbps < *options.m_min_download_mbps) {
            const double actual = result.m_download ? result.m_download->m_mbps : 0.0;
            return std::unexpected(AppError{
                .m_kind = ErrorKind::Network,
                .m_message = std::format("Threshold failed: download {:.2f} Mbps < minimum {:.2f} Mbps", actual,
                                         *options.m_min_download_mbps),
            });
        }
    }
    if (options.m_min_upload_mbps) {
        if (!result.m_upload || result.m_upload->m_mbps < *options.m_min_upload_mbps) {
            const double actual = result.m_upload ? result.m_upload->m_mbps : 0.0;
            return std::unexpected(AppError{
                .m_kind = ErrorKind::Network,
                .m_message = std::format("Threshold failed: upload {:.2f} Mbps < minimum {:.2f} Mbps", actual,
                                         *options.m_min_upload_mbps),
            });
        }
    }
    if (options.m_max_ping_ms) {
        if (!result.m_latency || result.m_latency->m_avg_ms > *options.m_max_ping_ms) {
            const double actual = result.m_latency ? result.m_latency->m_avg_ms : 0.0;
            return std::unexpected(AppError{
                .m_kind = ErrorKind::Network,
                .m_message =
                    std::format("Threshold failed: ping {:.2f} ms > maximum {:.2f} ms", actual, *options.m_max_ping_ms),
            });
        }
    }
    return {};
}

auto format_help(std::string_view program_name) -> std::string {
    return std::format("Usage: {0} [options]\n"
                       "\n"
                       "Internet speed test CLI & TUI written in functional C++23.\n"
                       "\n"
                       "Modes:\n"
                       "  --cli               Run non-interactive CLI mode (default)\n"
                       "  -t, --tui           Launch interactive live TUI mode\n"
                       "  --json              Emit final result as JSON to stdout\n"
                       "  --csv               Emit final result as CSV to stdout\n"
                       "  --quiet             Emit a single compact summary line\n"
                       "  --history           Display saved run history (also: `sp history`)\n"
                       "\n"
                       "Options:\n"
                       "  --quick             Quick preset (5 pings, 2 streams, 4s per phase)\n"
                       "  --pings <1..50>     Number of latency probes (default: 10)\n"
                       "  --streams <1..8>    Parallel transfer streams (default: 4)\n"
                       "  --duration <1..60>  Seconds per download/upload phase (default: 8)\n"
                       "  --endpoint <url>    Base URL (default: {1})\n"
                       "  --backend <name>    Backend adapter: cloudflare, librespeed, generic\n"
                       "  --units <u>         Display units: auto, mbps, mbs (default: auto)\n"
                       "  -o, --output <path> Write formatted output to a file\n"
                       "  --watch             Repeat every 60s until interrupted\n"
                       "  --repeat <5..86400> Repeat every N seconds until interrupted\n"
                       "  --min-download <m>  Exit 2 if download Mbps is below threshold\n"
                       "  --min-upload <m>    Exit 2 if upload Mbps is below threshold\n"
                       "  --max-ping <ms>     Exit 2 if average ping ms exceeds threshold\n"
                       "  --no-history        Do not append completed runs to history\n"
                       "  --history-limit <n> Number of history entries to display (1..500)\n"
                       "  -4, --ipv4          Force IPv4\n"
                       "  -6, --ipv6          Force IPv6\n"
                       "  --latency-only      Run only latency probes\n"
                       "  --skip-latency      Skip latency phase\n"
                       "  --skip-download     Skip download phase\n"
                       "  --skip-upload       Skip upload phase\n"
                       "  --proxy <url>       HTTP/SOCKS proxy URL\n"
                       "  --interface <name>  Bind to network interface or IP\n"
                       "  --header <k: v>     Extra HTTP header (repeatable)\n"
                       "  --color             Force ANSI colors\n"
                       "  --no-color          Disable ANSI colors\n"
                       "  -v, --version       Show version\n"
                       "  -h, --help          Show this help\n"
                       "\n"
                       "TUI controls:\n"
                       "  r / R / Enter       Rerun speed test\n"
                       "  g / G / Tab         Toggle Split/Overlay throughput view\n"
                       "  q / Q / Esc         Quit\n",
                       program_name.empty() ? "sp" : program_name, DEFAULT_ENDPOINT);
}

auto format_quiet_summary(const TestResult& result, SpeedUnit unit) -> std::string {
    const std::string ping =
        result.m_latency
            .transform([](const LatencyStats& lat) -> std::string { return std::format("{:.1f}ms", lat.m_avg_ms); })
            .value_or("N/A");
    const std::string down = result.m_download
                                 .transform([unit](const TransferStats& xfer) -> std::string {
                                     return format_speed_with_unit(xfer.m_mbps, unit);
                                 })
                                 .value_or("N/A");
    const std::string upl = result.m_upload
                                .transform([unit](const TransferStats& xfer) -> std::string {
                                    return format_speed_with_unit(xfer.m_mbps, unit);
                                })
                                .value_or("N/A");
    return std::format("ping={} down={} up={}\n", ping, down, upl);
}

auto format_cli_summary(const TestResult& result, bool use_color, SpeedUnit unit) -> std::string {
    const std::string_view reset = use_color ? "\x1b[0m" : "";
    const std::string_view bold = use_color ? "\x1b[1m" : "";
    const std::string_view dim = use_color ? "\x1b[2m" : "";
    const std::string_view green = use_color ? "\x1b[32m" : "";
    const std::string_view magenta = use_color ? "\x1b[35m" : "";
    const std::string_view yellow = use_color ? "\x1b[33m" : "";

    std::string out;
    out += std::format("{}speedtest v{}{}\n", bold, VERSION, reset);
    out += std::format("  {}Endpoint :{} {}\n", dim, reset, result.m_endpoint);
    if (!result.m_metadata.m_ip.empty()) {
        out += std::format("  {}IP       :{} {}\n", dim, reset, result.m_metadata.m_ip);
    }
    if (!result.m_metadata.m_isp.empty()) {
        out += std::format("  {}ISP      :{} {}\n", dim, reset, result.m_metadata.m_isp);
    }
    out += std::format("  {}Location :{} {}\n", dim, reset, format_location(result.m_metadata));
    if (!result.m_metadata.m_http_version.empty() || !result.m_metadata.m_server_ip.empty()) {
        out += std::format("  {}Protocol :{} {} ({} | dns {:.1f}ms | tcp {:.1f}ms | tls {:.1f}ms)\n", dim, reset,
                           result.m_metadata.m_http_version.empty() ? "HTTP" : result.m_metadata.m_http_version,
                           result.m_metadata.m_server_ip.empty() ? "—" : result.m_metadata.m_server_ip,
                           result.m_metadata.m_dns_ms, result.m_metadata.m_tcp_connect_ms,
                           result.m_metadata.m_tls_handshake_ms);
    }
    out += std::format("  {}Streams  :{} {}\n\n", dim, reset, result.m_streams);

    if (result.m_latency) {
        const auto& lat = *result.m_latency;
        out += std::format("  {}Latency  :{} {}{:.2f} ms{}  {}(min {:.2f} | med {:.2f} | p95 {:.2f} | max {:.2f} | "
                           "jitter {:.2f} | loss {:.1f}%){}\n",
                           dim, reset, yellow, lat.m_avg_ms, reset, dim, lat.m_min_ms, lat.m_median_ms, lat.m_p95_ms,
                           lat.m_max_ms, lat.m_jitter_ms, lat.m_packet_loss_pct, reset);
    } else {
        out += std::format("  {}Latency  :{} N/A\n", dim, reset);
    }

    if (result.m_download) {
        const auto& down = *result.m_download;
        out += std::format("  {}Download :{} {}{}{}  {}(peak {} | {} in {:.2f}s){}\n", dim, reset, green,
                           format_speed_with_unit(down.m_mbps, unit), reset, dim,
                           format_speed_with_unit(down.m_peak_mbps, unit), format_bytes(down.m_bytes), down.m_elapsed_s,
                           reset);
    } else {
        out += std::format("  {}Download :{} N/A\n", dim, reset);
    }

    if (result.m_upload) {
        const auto& upl = *result.m_upload;
        out += std::format("  {}Upload   :{} {}{}{}  {}(peak {} | {} in {:.2f}s){}\n", dim, reset, magenta,
                           format_speed_with_unit(upl.m_mbps, unit), reset, dim,
                           format_speed_with_unit(upl.m_peak_mbps, unit), format_bytes(upl.m_bytes), upl.m_elapsed_s,
                           reset);
    } else {
        out += std::format("  {}Upload   :{} N/A\n", dim, reset);
    }

    if (const auto bloat = compute_bufferbloat_rating(result.m_latency, result.m_download_loaded_latency,
                                                      result.m_upload_loaded_latency)) {
        const std::string dl_lat = result.m_download_loaded_latency
                                       .transform([](const LatencyStats& lat) -> std::string {
                                           return std::format("DL {:.1f}ms", lat.m_avg_ms);
                                       })
                                       .value_or("DL —");
        const std::string ul_lat = result.m_upload_loaded_latency
                                       .transform([](const LatencyStats& lat) -> std::string {
                                           return std::format("UL {:.1f}ms", lat.m_avg_ms);
                                       })
                                       .value_or("UL —");
        out += std::format("  {}Bloat    :{} {} ({})  {}[{} | {} | +{:.1f}ms]{}\n", dim, reset, bloat->m_grade,
                           bloat->m_label, dim, dl_lat, ul_lat, bloat->m_delta_ms, reset);
    }

    return out;
}

auto render_cli_progress(const Model& model) -> std::string {
    const std::string_view reset = model.m_use_color ? "\x1b[0m" : "";
    const std::string_view accent = model.m_use_color ? "\x1b[36m" : "";
    const std::string_view yellow = model.m_use_color ? "\x1b[33m" : "";
    const std::string_view green = model.m_use_color ? "\x1b[32m" : "";
    const std::string_view magenta = model.m_use_color ? "\x1b[35m" : "";
    const auto spin = CLI_SPINNER_FRAMES.at(model.m_frame % CLI_SPINNER_FRAMES.size());

    const auto make_bar = [](double ratio, std::size_t width) -> std::string {
        const double clamped = std::clamp(std::isfinite(ratio) ? ratio : 0.0, 0.0, 1.0);
        const auto filled = static_cast<std::size_t>(std::llround(clamped * static_cast<double>(width)));
        std::string out;
        out.reserve(width * UTF8_BLOCK_BYTES);
        for (std::size_t idx = 0; idx < filled; ++idx) {
            out += "█";
        }
        for (std::size_t idx = filled; idx < width; ++idx) {
            out += "░";
        }
        return out;
    };

    switch (model.m_phase) {
        case Phase::Metadata: return std::format("{}{}{} Discovering server...", accent, spin, reset);
        case Phase::Ping: {
            const auto avg = model.m_latency
                                 .transform([](const LatencyStats& lat) -> std::string {
                                     return std::format("{:.2f} ms", lat.m_avg_ms);
                                 })
                                 .value_or("...");
            return std::format("{}{}{} Latency  [{}/{}] avg {}", yellow, spin, reset, model.m_pings_sent,
                               model.m_pings_total, avg);
        }
        case Phase::Download:
            return std::format("{}{}{} Download [{}] {:3.0f}%  {} ({})", green, spin, reset,
                               make_bar(model.m_download_progress, CLI_BAR_WIDTH),
                               model.m_download_progress * PERCENT_SCALE, format_speed(model.m_download_current_mbps),
                               format_bytes(model.m_download_bytes));
        case Phase::Upload:
            return std::format("{}{}{} Upload   [{}] {:3.0f}%  {} ({})", magenta, spin, reset,
                               make_bar(model.m_upload_progress, CLI_BAR_WIDTH),
                               model.m_upload_progress * PERCENT_SCALE, format_speed(model.m_upload_current_mbps),
                               format_bytes(model.m_upload_bytes));
        case Phase::Idle:
        case Phase::Complete:
        case Phase::Failed:
        case Phase::Cancelled: return std::string{phase_label(model.m_phase)};
    }
    std::unreachable();
}

} // namespace speedtest
