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
            .m_message = "Options --cli, --tui, and --json are mutually exclusive",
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
    return std::unexpected(AppError{
        .m_kind = ErrorKind::InvalidArgument,
        .m_message = std::format("Unknown option: '{}'. Use --help for usage.", arg),
    });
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
    if (arg == "-4" || arg == "--ipv4") {
        return set_ip_version(state, IpVersion::V4);
    }
    if (arg == "-6" || arg == "--ipv6") {
        return set_ip_version(state, IpVersion::V6);
    }
    if (arg == "--skip-latency") {
        state.m_options.m_config.m_run_latency = false;
        return {};
    }
    if (arg == "--skip-download") {
        state.m_options.m_config.m_run_download = false;
        return {};
    }
    if (arg == "--skip-upload") {
        state.m_options.m_config.m_run_upload = false;
        return {};
    }
    if (arg == "--latency-only") {
        state.m_options.m_config.m_run_latency = true;
        state.m_options.m_config.m_run_download = false;
        state.m_options.m_config.m_run_upload = false;
        return {};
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

auto format_help(std::string_view program_name) -> std::string {
    return std::format("Usage: {0} [options]\n"
                       "\n"
                       "Internet speed test CLI & TUI written in functional C++23.\n"
                       "\n"
                       "Modes:\n"
                       "  --cli               Run non-interactive CLI mode (default)\n"
                       "  -t, --tui           Launch interactive live TUI mode\n"
                       "  --json              Emit final result as JSON to stdout\n"
                       "\n"
                       "Options:\n"
                       "  --quick             Quick preset (5 pings, 2 streams, 4s per phase)\n"
                       "  --pings <1..50>     Number of latency probes (default: 10)\n"
                       "  --streams <1..8>    Parallel transfer streams (default: 4)\n"
                       "  --duration <1..60>  Seconds per download/upload phase (default: 8)\n"
                       "  --endpoint <url>    Base URL (default: {1})\n"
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

auto format_cli_summary(const TestResult& result, bool use_color) -> std::string {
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
                           format_speed(down.m_mbps), reset, dim, format_speed(down.m_peak_mbps),
                           format_bytes(down.m_bytes), down.m_elapsed_s, reset);
    } else {
        out += std::format("  {}Download :{} N/A\n", dim, reset);
    }

    if (result.m_upload) {
        const auto& upl = *result.m_upload;
        out += std::format("  {}Upload   :{} {}{}{}  {}(peak {} | {} in {:.2f}s){}\n", dim, reset, magenta,
                           format_speed(upl.m_mbps), reset, dim, format_speed(upl.m_peak_mbps),
                           format_bytes(upl.m_bytes), upl.m_elapsed_s, reset);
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
