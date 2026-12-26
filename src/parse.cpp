#include "parse.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <ranges>

namespace speedtest {
namespace {

constexpr std::size_t MAX_META_BYTES = 64uz * 1024uz;
constexpr std::size_t MAX_URL_BYTES = 2048uz;
constexpr std::size_t MAX_FIELD_BYTES = 256uz;

[[nodiscard]] std::string_view trim(std::string_view sv) noexcept {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
        sv.remove_suffix(1);
    }
    return sv;
}

[[nodiscard]] Result<std::size_t> parse_bounded_size(
    std::string_view text,
    std::string_view name,
    std::size_t min_val,
    std::size_t max_val) {
    std::size_t value = 0;
    const auto* begin = text.data();
    const auto* end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(begin, end, value);
    if (ec != std::errc{} || ptr != end) {
        return std::unexpected(AppError{
            .m_kind = ErrorKind::InvalidArgument,
            .m_message = std::format("Invalid value '{}' for {} (expected integer in [{}, {}])", text, name, min_val, max_val),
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

[[nodiscard]] Result<std::string_view> take_value(
    std::span<const std::string_view> args,
    std::size_t& idx,
    std::string_view flag) {
    if (idx + 1 >= args.size()) {
        return std::unexpected(AppError{
            .m_kind = ErrorKind::InvalidArgument,
            .m_message = std::format("Missing value for option {}", flag),
        });
    }
    ++idx;
    return args[idx];
}

[[nodiscard]] bool has_control_or_space(std::string_view sv) noexcept {
    return std::ranges::any_of(sv, [](char ch) {
        const auto uch = static_cast<unsigned char>(ch);
        return uch <= 0x20u || uch == 0x7fu;
    });
}

[[nodiscard]] std::optional<std::string> extract_json_string(std::string_view json, std::string_view key) {
    const std::string needle = std::format("\"{}\"", key);
    std::size_t pos = 0;
    while (pos < json.size()) {
        pos = json.find(needle, pos);
        if (pos == std::string_view::npos) {
            return std::nullopt;
        }
        pos += needle.size();
        while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\r' || json[pos] == '\n')) {
            ++pos;
        }
        if (pos >= json.size() || json[pos] != ':') {
            continue;
        }
        ++pos;
        while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\r' || json[pos] == '\n')) {
            ++pos;
        }
        if (pos >= json.size() || json[pos] != '"') {
            return std::nullopt;
        }
        ++pos;

        std::string out;
        out.reserve(32);
        while (pos < json.size() && out.size() < MAX_FIELD_BYTES) {
            const char ch = json[pos++];
            if (ch == '"') {
                return out;
            }
            if (ch == '\\') {
                if (pos >= json.size()) {
                    return std::nullopt;
                }
                const char esc = json[pos++];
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
                out.push_back(ch);
            }
        }
        return std::nullopt;
    }
    return std::nullopt;
}

[[nodiscard]] Result<double> parse_double(std::string_view text) {
    double value = 0.0;
    const auto* begin = text.data();
    const auto* end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(begin, end, value);
    if (ec != std::errc{} || ptr != end || !std::isfinite(value)) {
        return std::unexpected(AppError{
            .m_kind = ErrorKind::InvalidArgument,
            .m_message = "Invalid floating-point value",
        });
    }
    return value;
}

[[nodiscard]] std::string_view take_non_empty(std::string_view a, std::string_view b) noexcept {
    return a.empty() ? b : a;
}

} // namespace

Result<std::string> validate_endpoint(std::string_view raw_url) {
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
    auto rest = url.substr(scheme_len);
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

Result<CliOptions> parse_cli(std::span<const std::string_view> args) {
    CliOptions options{};
    bool saw_mode = false;
    bool saw_pings = false;
    bool saw_streams = false;
    bool saw_duration = false;

    const auto set_mode = [&](OutputMode mode) -> Result<void> {
        if (mode == OutputMode::Help || mode == OutputMode::Version) {
            options.m_mode = mode;
            return {};
        }
        if (saw_mode && options.m_mode != mode) {
            return std::unexpected(AppError{
                .m_kind = ErrorKind::InvalidArgument,
                .m_message = "Options --cli, --tui, and --json are mutually exclusive",
            });
        }
        options.m_mode = mode;
        saw_mode = true;
        return {};
    };

    for (std::size_t i = 0; i < args.size(); ++i) {
        const auto arg = args[i];
        if (arg == "-h" || arg == "--help") {
            return set_mode(OutputMode::Help).transform([&] { return options; });
        }
        if (arg == "-v" || arg == "--version") {
            return set_mode(OutputMode::Version).transform([&] { return options; });
        }
        if (arg == "-t" || arg == "--tui") {
            if (auto res = set_mode(OutputMode::Tui); !res) {
                return std::unexpected(res.error());
            }
        } else if (arg == "--cli") {
            if (auto res = set_mode(OutputMode::Cli); !res) {
                return std::unexpected(res.error());
            }
        } else if (arg == "--json") {
            if (auto res = set_mode(OutputMode::Json); !res) {
                return std::unexpected(res.error());
            }
        } else if (arg == "--no-color") {
            options.m_color = ColorPolicy::Never;
        } else if (arg == "--color") {
            options.m_color = ColorPolicy::Always;
        } else if (arg == "--quick") {
            options.m_quick = true;
        } else if (arg == "--pings") {
            const auto parsed = take_value(args, i, arg).and_then([](std::string_view v) {
                return parse_bounded_size(v, "--pings", 1, 50);
            });
            if (!parsed) {
                return std::unexpected(parsed.error());
            }
            options.m_config.m_ping_count = *parsed;
            saw_pings = true;
        } else if (arg == "--streams") {
            const auto parsed = take_value(args, i, arg).and_then([](std::string_view v) {
                return parse_bounded_size(v, "--streams", 1, 8);
            });
            if (!parsed) {
                return std::unexpected(parsed.error());
            }
            options.m_config.m_stream_count = *parsed;
            saw_streams = true;
        } else if (arg == "--duration") {
            const auto parsed = take_value(args, i, arg).and_then([](std::string_view v) {
                return parse_bounded_size(v, "--duration", 1, 60);
            });
            if (!parsed) {
                return std::unexpected(parsed.error());
            }
            options.m_config.m_phase_duration = std::chrono::seconds{static_cast<std::int64_t>(*parsed)};
            saw_duration = true;
        } else if (arg == "--endpoint" || arg == "--server") {
            const auto parsed = take_value(args, i, arg).and_then(validate_endpoint);
            if (!parsed) {
                return std::unexpected(parsed.error());
            }
            options.m_config.m_endpoint = *parsed;
        } else {
            return std::unexpected(AppError{
                .m_kind = ErrorKind::InvalidArgument,
                .m_message = std::format("Unknown option: '{}'. Use --help for usage.", arg),
            });
        }
    }

    if (options.m_quick) {
        if (!saw_pings) {
            options.m_config.m_ping_count = 5;
        }
        if (!saw_streams) {
            options.m_config.m_stream_count = 2;
        }
        if (!saw_duration) {
            options.m_config.m_phase_duration = std::chrono::seconds{4};
        }
    }

    return options;
}

Metadata parse_trace(std::string_view body) {
    Metadata meta{};
    if (body.size() > MAX_META_BYTES) {
        body = body.substr(0, MAX_META_BYTES);
    }
    for (auto line_range : body | std::views::split('\n')) {
        const auto raw_line = std::string_view{line_range.data(), line_range.size()};
        const auto line = trim(raw_line);
        const auto eq = line.find('=');
        if (eq == std::string_view::npos) {
            continue;
        }
        const auto key = trim(line.substr(0, eq));
        const auto value = trim(line.substr(eq + 1)).substr(0, MAX_FIELD_BYTES);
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

Metadata parse_meta_json(std::string_view body) {
    if (body.size() > MAX_META_BYTES) {
        body = body.substr(0, MAX_META_BYTES);
    }
    Metadata meta{};
    if (const auto ip = extract_json_string(body, "clientIp")) {
        meta.m_ip = *ip;
    }
    if (const auto isp = extract_json_string(body, "asOrganization")) {
        meta.m_isp = *isp;
    }
    if (const auto city = extract_json_string(body, "city")) {
        meta.m_city = *city;
    }
    if (const auto region = extract_json_string(body, "region")) {
        meta.m_region = *region;
    }
    if (const auto country = extract_json_string(body, "country")) {
        meta.m_country = *country;
    }
    if (const auto colo = extract_json_string(body, "colo")) {
        meta.m_colo = *colo;
    }
    return meta;
}

Metadata merge_metadata(Metadata primary, const Metadata& fallback) {
    primary.m_ip = std::string{take_non_empty(primary.m_ip, fallback.m_ip)};
    primary.m_isp = std::string{take_non_empty(primary.m_isp, fallback.m_isp)};
    primary.m_city = std::string{take_non_empty(primary.m_city, fallback.m_city)};
    primary.m_region = std::string{take_non_empty(primary.m_region, fallback.m_region)};
    primary.m_country = std::string{take_non_empty(primary.m_country, fallback.m_country)};
    primary.m_colo = std::string{take_non_empty(primary.m_colo, fallback.m_colo)};
    return primary;
}

std::optional<double> parse_server_timing_ms(std::string_view header_line) {
    constexpr std::string_view MARKER = "cfRequestDuration";
    const auto start = header_line.find(MARKER);
    if (start == std::string_view::npos) {
        return std::nullopt;
    }
    const auto dur_pos = header_line.find("dur=", start + MARKER.size());
    if (dur_pos == std::string_view::npos) {
        return std::nullopt;
    }
    auto value_part = header_line.substr(dur_pos + 4);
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

std::string format_help(std::string_view program_name) {
    return std::format(
        "Usage: {0} [options]\n"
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
        program_name.empty() ? "speedtest" : program_name,
        DEFAULT_ENDPOINT);
}

} // namespace speedtest
