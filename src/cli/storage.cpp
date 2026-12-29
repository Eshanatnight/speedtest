#include "cli/storage.hpp"

#include "core/domain.hpp"
#include "core/metrics.hpp"

#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace speedtest {

static constexpr std::size_t MAX_CONFIG_FILE_BYTES = 16UZ * BYTES_PER_KIB;

namespace {
struct FieldKey {
    std::string_view m_name;
};
} // namespace

[[nodiscard]] static auto trim_sv(std::string_view text) noexcept -> std::string_view {
    while (!text.empty() &&
           (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' || text.front() == '\n')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' || text.back() == '\n')) {
        text.remove_suffix(1);
    }
    return text;
}

[[nodiscard]] static auto get_env_dir(const char* name) -> std::optional<std::filesystem::path> {
#ifdef _WIN32
    struct FreeDeleter {
        auto operator()(char* ptr) const noexcept -> void {
            std::free(ptr); // NOLINT(cppcoreguidelines-no-malloc,hicpp-no-malloc,cppcoreguidelines-owning-memory)
        }
    };
    char* raw = nullptr;
    std::size_t len = 0;
    const bool failed = ::_dupenv_s(&raw, &len, name) != 0;
    const std::unique_ptr<char, FreeDeleter> owner{raw};
    if (failed || !owner || len <= 1UZ || *owner == '\0') {
        return std::nullopt;
    }
    return std::filesystem::path{owner.get()};
#else
    const char* raw = std::getenv(name); // NOLINT(concurrency-mt-unsafe)
    if (raw == nullptr || *raw == '\0') {
        return std::nullopt;
    }
    return std::filesystem::path{raw};
#endif
}

[[nodiscard]] static auto extract_json_str(std::string_view line, FieldKey key) -> std::string {
    const std::string needle = std::format("\"{}\":", key.m_name);
    const auto pos = line.find(needle);
    if (pos == std::string_view::npos) {
        return {};
    }
    auto rest = trim_sv(line.substr(pos + needle.size()));
    if (rest.empty() || rest.front() != '"') {
        return {};
    }
    rest.remove_prefix(1);
    std::string out;
    while (!rest.empty()) {
        const char chr = rest.front();
        rest.remove_prefix(1);
        if (chr == '"') {
            return out;
        }
        if (chr == '\\' && !rest.empty()) {
            out.push_back(rest.front());
            rest.remove_prefix(1);
        } else {
            out.push_back(chr);
        }
    }
    return out;
}

[[nodiscard]] static auto extract_json_num(std::string_view line, FieldKey key) -> double {
    const std::string needle = std::format("\"{}\":", key.m_name);
    const auto pos = line.find(needle);
    if (pos == std::string_view::npos) {
        return 0.0;
    }
    auto rest = trim_sv(line.substr(pos + needle.size()));
    const auto stop = rest.find_first_of(",}");
    if (stop != std::string_view::npos) {
        rest = trim_sv(rest.substr(0, stop));
    }
    double val = 0.0;
    const auto* begin = std::to_address(rest.begin());
    const auto* end = std::to_address(rest.end());
    const auto [ptr, ec] = std::from_chars(begin, end, val);
    if (ec != std::errc{} || ptr != end || !std::isfinite(val)) {
        return 0.0;
    }
    return val;
}

auto default_config_path() -> std::optional<std::filesystem::path> {
#ifdef _WIN32
    if (const auto appdata = get_env_dir("APPDATA")) {
        return *appdata / "speedtest" / "config.ini";
    }
    return std::nullopt;
#else
    if (const auto xdg = get_env_dir("XDG_CONFIG_HOME")) {
        return *xdg / "speedtest" / "config.ini";
    }
    if (const auto home = get_env_dir("HOME")) {
        return *home / ".config" / "speedtest" / "config.ini";
    }
    return std::nullopt;
#endif
}

auto default_history_path() -> std::optional<std::filesystem::path> {
#ifdef _WIN32
    if (const auto local = get_env_dir("LOCALAPPDATA")) {
        return *local / "speedtest" / "history.jsonl";
    }
    return std::nullopt;
#else
    if (const auto xdg = get_env_dir("XDG_STATE_HOME")) {
        return *xdg / "speedtest" / "history.jsonl";
    }
    if (const auto home = get_env_dir("HOME")) {
        return *home / ".local" / "state" / "speedtest" / "history.jsonl";
    }
    return std::nullopt;
#endif
}

auto parse_config_ini(std::string_view content) -> std::vector<std::string> {
    std::vector<std::string> args;
    if (content.size() > MAX_CONFIG_FILE_BYTES) {
        content = content.substr(0, MAX_CONFIG_FILE_BYTES);
    }
    for (auto line_range : content | std::views::split('\n')) {
        const auto line = trim_sv(std::string_view{line_range.data(), line_range.size()});
        if (line.empty() || line.starts_with('#') || line.starts_with(';') || line.starts_with('[')) {
            continue;
        }
        const auto eq_pos = line.find('=');
        if (eq_pos == std::string_view::npos) {
            continue;
        }
        const auto key = trim_sv(line.substr(0, eq_pos));
        const auto val = trim_sv(line.substr(eq_pos + 1));
        if (key == "endpoint" || key == "server") {
            args.emplace_back("--endpoint");
            args.emplace_back(val);
        } else if (key == "pings") {
            args.emplace_back("--pings");
            args.emplace_back(val);
        } else if (key == "streams") {
            args.emplace_back("--streams");
            args.emplace_back(val);
        } else if (key == "duration") {
            args.emplace_back("--duration");
            args.emplace_back(val);
        } else if (key == "units") {
            args.emplace_back("--units");
            args.emplace_back(val);
        } else if (key == "proxy") {
            args.emplace_back("--proxy");
            args.emplace_back(val);
        } else if (key == "interface") {
            args.emplace_back("--interface");
            args.emplace_back(val);
        } else if (key == "no_color" && (val == "true" || val == "1" || val == "yes")) {
            args.emplace_back("--no-color");
        } else if (key == "no_history" && (val == "true" || val == "1" || val == "yes")) {
            args.emplace_back("--no-history");
        }
    }
    return args;
}

auto load_config_args(const std::filesystem::path& path) -> std::vector<std::string> {
    std::error_code err_code;
    if (!std::filesystem::is_regular_file(path, err_code)) {
        return {};
    }
    const std::ifstream file{path};
    if (!file) {
        return {};
    }
    std::ostringstream buf;
    buf << file.rdbuf();
    return parse_config_ini(buf.str());
}

auto format_history_jsonl(const TestResult& result) -> std::string {
    const auto quality = compute_quality_rating(result.m_latency, result.m_download, result.m_upload);
    const auto bloat =
        compute_bufferbloat_rating(result.m_latency, result.m_download_loaded_latency, result.m_upload_loaded_latency);
    const double ping_ms = result.m_latency ? result.m_latency->m_avg_ms : 0.0;
    const double down_mbps = result.m_download ? result.m_download->m_mbps : 0.0;
    const double up_mbps = result.m_upload ? result.m_upload->m_mbps : 0.0;
    return std::format(R"({{"timestamp":"{}","endpoint":"{}","colo":"{}","ping_avg_ms":{:.2f},)"
                       R"("download_mbps":{:.2f},"upload_mbps":{:.2f},"grade":"{}","bloat_grade":"{}"}})"
                       "\n",
                       json_escape(result.m_timestamp_utc), json_escape(result.m_endpoint),
                       json_escape(result.m_metadata.m_colo), ping_ms, down_mbps, up_mbps,
                       quality ? json_escape(quality->m_grade) : "", bloat ? json_escape(bloat->m_grade) : "");
}

auto parse_history_jsonl(std::string_view content, std::size_t max_entries) -> std::vector<HistoryEntry> {
    std::vector<HistoryEntry> entries;
    for (auto line_range : content | std::views::split('\n')) {
        const auto line = trim_sv(std::string_view{line_range.data(), line_range.size()});
        if (line.empty() || !line.starts_with('{')) {
            continue;
        }
        HistoryEntry entry{
            .m_timestamp = extract_json_str(line, FieldKey{"timestamp"}),
            .m_endpoint = extract_json_str(line, FieldKey{"endpoint"}),
            .m_colo = extract_json_str(line, FieldKey{"colo"}),
            .m_grade = extract_json_str(line, FieldKey{"grade"}),
            .m_bloat_grade = extract_json_str(line, FieldKey{"bloat_grade"}),
            .m_ping_avg_ms = extract_json_num(line, FieldKey{"ping_avg_ms"}),
            .m_download_mbps = extract_json_num(line, FieldKey{"download_mbps"}),
            .m_upload_mbps = extract_json_num(line, FieldKey{"upload_mbps"}),
        };
        entries.push_back(std::move(entry));
    }
    if (max_entries > 0 && entries.size() > max_entries) {
        entries.erase(entries.begin(), entries.begin() + static_cast<std::ptrdiff_t>(entries.size() - max_entries));
    }
    return entries;
}

auto append_history(const std::filesystem::path& path, const TestResult& result) -> Result<void> {
    std::error_code err_code;
    if (const auto parent = path.parent_path(); !parent.empty()) {
        std::filesystem::create_directories(parent, err_code);
        if (err_code) {
            return std::unexpected(AppError{
                .m_kind = ErrorKind::Internal,
                .m_message = "Failed to create history directory",
            });
        }
    }
    std::ofstream file{path, std::ios::out | std::ios::app};
    if (!file) {
        return std::unexpected(AppError{
            .m_kind = ErrorKind::Internal,
            .m_message = "Failed to open history file",
        });
    }
    const std::string line = format_history_jsonl(result);
    file.write(line.data(), static_cast<std::streamsize>(line.size()));
    if (!file) {
        return std::unexpected(AppError{
            .m_kind = ErrorKind::Internal,
            .m_message = "Failed to append history entry",
        });
    }
    return {};
}

auto load_history(const std::filesystem::path& path, std::size_t max_entries) -> std::vector<HistoryEntry> {
    std::error_code err_code;
    if (!std::filesystem::is_regular_file(path, err_code)) {
        return {};
    }
    const std::ifstream file{path};
    if (!file) {
        return {};
    }
    std::ostringstream buf;
    buf << file.rdbuf();
    return parse_history_jsonl(buf.str(), max_entries);
}

auto format_history_table(std::span<const HistoryEntry> entries, SpeedUnit unit) -> std::string {
    if (entries.empty()) {
        return "No saved speed test history yet.\n";
    }
    std::string out = std::format("{:<21} {:<5} {:>10} {:>13} {:>13} {:<6} {:<5}\n", "TIMESTAMP", "COLO", "PING",
                                  "DOWNLOAD", "UPLOAD", "GRADE", "BLOAT");
    for (const auto& entry : entries) {
        out += std::format(
            "{:<21} {:<5} {:>8.1f}ms {:>13} {:>13} {:<6} {:<5}\n", entry.m_timestamp.empty() ? "—" : entry.m_timestamp,
            entry.m_colo.empty() ? "—" : entry.m_colo, entry.m_ping_avg_ms,
            format_speed_with_unit(entry.m_download_mbps, unit), format_speed_with_unit(entry.m_upload_mbps, unit),
            entry.m_grade.empty() ? "—" : entry.m_grade, entry.m_bloat_grade.empty() ? "—" : entry.m_bloat_grade);
    }
    return out;
}

auto format_history_delta(const TestResult& current, const HistoryEntry& previous) -> std::string {
    if (!current.m_download || !current.m_upload) {
        return {};
    }
    const double dl_delta = current.m_download->m_mbps - previous.m_download_mbps;
    const double ul_delta = current.m_upload->m_mbps - previous.m_upload_mbps;
    const double ping_delta = current.m_latency ? (current.m_latency->m_avg_ms - previous.m_ping_avg_ms) : 0.0;
    return std::format("  vs prev  : down {:+.2f} Mbps | up {:+.2f} Mbps | ping {:+.1f} ms\n", dl_delta, ul_delta,
                       ping_delta);
}

} // namespace speedtest
