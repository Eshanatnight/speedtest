#include "parse.hpp"

#include "domain.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>

namespace speedtest {

static constexpr std::size_t MAX_META_BYTES = 64UZ * BYTES_PER_KIB;
static constexpr std::size_t MAX_URL_BYTES = 2048UZ;
static constexpr std::size_t MAX_FIELD_BYTES = 256UZ;
static constexpr std::size_t JSON_RESERVE_BYTES = 32UZ;
static constexpr unsigned char ASCII_SPACE = 0x20U;
static constexpr unsigned char ASCII_DEL = 0x7fU;
static constexpr std::size_t MIN_PINGS = 1;
static constexpr std::size_t MAX_PINGS = 50;
static constexpr std::size_t MIN_STREAMS = 1;
static constexpr std::size_t MAX_STREAMS = 8;
static constexpr std::size_t MIN_DURATION_SECONDS = 1;
static constexpr std::size_t MAX_DURATION_SECONDS = 60;
static constexpr std::size_t QUICK_PING_COUNT = 5;
static constexpr std::size_t QUICK_STREAM_COUNT = 2;
static constexpr std::int64_t QUICK_DURATION_SECONDS = 4;
static constexpr std::size_t DUR_TOKEN_LENGTH = 4;

[[nodiscard]] static auto trim(std::string_view text) noexcept -> std::string_view {
    while (!text.empty() &&
           (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' || text.front() == '\n')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' || text.back() == '\n')) {
        text.remove_suffix(1);
    }
    return text;
}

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

[[nodiscard]] static auto has_control_or_space(std::string_view text) noexcept -> bool {
    return std::ranges::any_of(text, [](char chr) -> bool {
        const auto uch = static_cast<unsigned char>(chr);
        return uch <= ASCII_SPACE || uch == ASCII_DEL;
    });
}

namespace {
struct JsonKey {
    std::string_view m_name;
};
} // namespace

static auto skip_json_ws(std::string_view& rest) noexcept -> void {
    while (!rest.empty() &&
           (rest.front() == ' ' || rest.front() == '\t' || rest.front() == '\r' || rest.front() == '\n')) {
        rest.remove_prefix(1);
    }
}

[[nodiscard]] static auto read_json_string_body(std::string_view& rest) -> std::optional<std::string> {
    std::string out;
    out.reserve(JSON_RESERVE_BYTES);
    while (!rest.empty() && out.size() < MAX_FIELD_BYTES) {
        const char chr = rest.front();
        rest.remove_prefix(1);
        if (chr == '"') {
            return out;
        }
        if (chr == '\\') {
            if (rest.empty()) {
                return std::nullopt;
            }
            const char esc = rest.front();
            rest.remove_prefix(1);
            switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                default: out.push_back(esc); break;
            }
        } else {
            out.push_back(chr);
        }
    }
    return std::nullopt;
}

[[nodiscard]] static auto extract_json_string(std::string_view json, JsonKey key) -> std::optional<std::string> {
    const std::string needle = std::format("\"{}\"", key.m_name);
    std::string_view rest = json;
    while (!rest.empty()) {
        const auto pos = rest.find(needle);
        if (pos == std::string_view::npos) {
            return std::nullopt;
        }
        rest.remove_prefix(pos + needle.size());
        skip_json_ws(rest);
        if (rest.empty() || rest.front() != ':') {
            continue;
        }
        rest.remove_prefix(1);
        skip_json_ws(rest);
        if (rest.empty() || rest.front() != '"') {
            return std::nullopt;
        }
        rest.remove_prefix(1);
        return read_json_string_body(rest);
    }
    return std::nullopt;
}

[[nodiscard]] static auto parse_double(std::string_view text) -> Result<double> {
    double value = 0.0;
    const auto* begin = std::to_address(text.begin());
    const auto* end = std::to_address(text.end());
    const auto [ptr, err_code] = std::from_chars(begin, end, value);
    if (err_code != std::errc{} || ptr != end || !std::isfinite(value)) {
        return std::unexpected(AppError{
            .m_kind = ErrorKind::InvalidArgument,
            .m_message = "Invalid floating-point value",
        });
    }
    return value;
}

[[nodiscard]] static auto take_non_empty(std::string_view primary, std::string_view fallback) noexcept
    -> std::string_view {
    return primary.empty() ? fallback : primary;
}

auto validate_endpoint(std::string_view raw_url) -> Result<std::string> {
    const auto url = trim(raw_url);
    if (url.empty() || url.size() > MAX_URL_BYTES) {
        return std::unexpected(AppError{
            .m_kind = ErrorKind::InvalidArgument,
            .m_message = "Endpoint URL must be non-empty and reasonably sized",
        });
    }
    if (has_control_or_space(url)) {
        return std::unexpected(AppError{
            .m_kind = ErrorKind::InvalidArgument,
            .m_message = "Endpoint URL must not contain whitespace or control characters",
        });
    }
    const bool is_https = url.starts_with("https://");
    const bool is_http = url.starts_with("http://");
    if (!is_https && !is_http) {
        return std::unexpected(AppError{
            .m_kind = ErrorKind::InvalidArgument,
            .m_message = std::format("Endpoint URL '{}' must start with https:// or http://", url),
        });
    }
    const auto scheme_len = is_https ? std::string_view{"https://"}.size() : std::string_view{"http://"}.size();
    const auto rest = url.substr(scheme_len);
    const auto slash_pos = rest.find('/');
    const auto authority = slash_pos == std::string_view::npos ? rest : rest.substr(0, slash_pos);
    if (authority.empty()) {
        return std::unexpected(AppError{
            .m_kind = ErrorKind::InvalidArgument,
            .m_message = std::format("Endpoint URL '{}' is missing a host", url),
        });
    }

    auto normalized = std::string{url};
    while (normalized.size() > scheme_len && normalized.back() == '/') {
        normalized.pop_back();
    }
    return normalized;
}

namespace {
struct CliParseState {
    CliOptions m_options;
    bool m_saw_mode = false;
    bool m_saw_pings = false;
    bool m_saw_streams = false;
    bool m_saw_duration = false;
    bool m_stop = false;
};
} // namespace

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
        const auto parsed = take_value(args, idx, arg).and_then(validate_endpoint);
        if (!parsed) {
            return std::unexpected(parsed.error());
        }
        state.m_options.m_config.m_endpoint = *parsed;
        return {};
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

    return state.m_options;
}

auto parse_trace(std::string_view body) -> Metadata {
    Metadata meta{};
    if (body.size() > MAX_META_BYTES) {
        body = body.substr(0, MAX_META_BYTES);
    }
    for (auto line_range : body | std::views::split('\n')) {
        const auto raw_line = std::string_view{line_range.data(), line_range.size()};
        const auto line = trim(raw_line);
        const auto eq_pos = line.find('=');
        if (eq_pos == std::string_view::npos) {
            continue;
        }
        const auto key = trim(line.substr(0, eq_pos));
        const auto value = trim(line.substr(eq_pos + 1)).substr(0, MAX_FIELD_BYTES);
        if (key == "ip") {
            meta.m_ip = std::string{value};
        } else if (key == "colo") {
            meta.m_colo = std::string{value};
        } else if (key == "loc") {
            meta.m_country = std::string{value};
        }
    }
    return meta;
}

auto parse_meta_json(std::string_view body) -> Metadata {
    if (body.size() > MAX_META_BYTES) {
        body = body.substr(0, MAX_META_BYTES);
    }
    Metadata meta{};
    if (const auto ip_addr = extract_json_string(body, JsonKey{"clientIp"})) {
        meta.m_ip = *ip_addr;
    }
    if (const auto isp = extract_json_string(body, JsonKey{"asOrganization"})) {
        meta.m_isp = *isp;
    }
    if (const auto city = extract_json_string(body, JsonKey{"city"})) {
        meta.m_city = *city;
    }
    if (const auto region = extract_json_string(body, JsonKey{"region"})) {
        meta.m_region = *region;
    }
    if (const auto country = extract_json_string(body, JsonKey{"country"})) {
        meta.m_country = *country;
    }
    if (const auto colo = extract_json_string(body, JsonKey{"colo"})) {
        meta.m_colo = *colo;
    }
    return meta;
}

auto merge_metadata(Metadata primary, const Metadata& fallback) -> Metadata {
    primary.m_ip = std::string{take_non_empty(primary.m_ip, fallback.m_ip)};
    primary.m_isp = std::string{take_non_empty(primary.m_isp, fallback.m_isp)};
    primary.m_city = std::string{take_non_empty(primary.m_city, fallback.m_city)};
    primary.m_region = std::string{take_non_empty(primary.m_region, fallback.m_region)};
    primary.m_country = std::string{take_non_empty(primary.m_country, fallback.m_country)};
    primary.m_colo = std::string{take_non_empty(primary.m_colo, fallback.m_colo)};
    return primary;
}

auto parse_server_timing_ms(std::string_view header_line) -> std::optional<double> {
    constexpr std::string_view MARKER = "cfRequestDuration";
    const auto start = header_line.find(MARKER);
    if (start == std::string_view::npos) {
        return std::nullopt;
    }
    const auto dur_pos = header_line.find("dur=", start + MARKER.size());
    if (dur_pos == std::string_view::npos) {
        return std::nullopt;
    }
    auto value_part = header_line.substr(dur_pos + DUR_TOKEN_LENGTH);
    const auto stop = value_part.find_first_of(",; \t\r\n");
    if (stop != std::string_view::npos) {
        value_part = value_part.substr(0, stop);
    }
    const auto parsed = parse_double(value_part);
    if (!parsed || *parsed < 0.0) {
        return std::nullopt;
    }
    return *parsed;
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
                       "  --color             Force ANSI colors\n"
                       "  --no-color          Disable ANSI colors\n"
                       "  -v, --version       Show version\n"
                       "  -h, --help          Show this help\n"
                       "\n"
                       "TUI controls:\n"
                       "  r / Enter           Rerun speed test\n"
                       "  q / Esc / Ctrl+C    Quit\n",
                       program_name.empty() ? "speedtest" : program_name, DEFAULT_ENDPOINT);
}

} // namespace speedtest
