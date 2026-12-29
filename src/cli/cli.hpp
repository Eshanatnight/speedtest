#ifndef CLI_HPP
#define CLI_HPP

#include "core/domain.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace speedtest {

enum class OutputMode : std::uint8_t {
    Cli,
    Tui,
    Json,
    Csv,
    Quiet,
    History,
    Help,
    Version,
};

enum class ColorPolicy : std::uint8_t {
    Auto,
    Always,
    Never,
};

inline constexpr std::size_t DEFAULT_CLI_HISTORY_LIMIT = 20;

struct CliOptions {
    OutputMode m_mode = OutputMode::Cli;
    ColorPolicy m_color = ColorPolicy::Auto;
    SpeedUnit m_unit = SpeedUnit::Auto;
    bool m_quick = false;
    bool m_no_history = false;
    std::size_t m_history_limit = DEFAULT_CLI_HISTORY_LIMIT;
    std::string m_output_path{};
    std::size_t m_repeat_interval_s = 0;
    std::optional<double> m_min_download_mbps{};
    std::optional<double> m_min_upload_mbps{};
    std::optional<double> m_max_ping_ms{};
    SpeedTestConfig m_config{};
};

[[nodiscard]] auto parse_cli(std::span<const std::string_view> args) -> Result<CliOptions>;
[[nodiscard]] auto check_thresholds(const TestResult& result, const CliOptions& options) -> Result<void>;
[[nodiscard]] auto format_help(std::string_view program_name) -> std::string;
[[nodiscard]] auto format_cli_summary(const TestResult& result, bool use_color, SpeedUnit unit) -> std::string;
[[nodiscard]] auto format_quiet_summary(const TestResult& result, SpeedUnit unit) -> std::string;
[[nodiscard]] auto render_cli_progress(const Model& model) -> std::string;

} // namespace speedtest

#endif // CLI_HPP
