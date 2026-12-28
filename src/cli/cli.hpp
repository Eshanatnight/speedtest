#ifndef CLI_HPP
#define CLI_HPP

#include "core/domain.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace speedtest {

enum class OutputMode : std::uint8_t {
    Cli,
    Tui,
    Json,
    Help,
    Version,
};

enum class ColorPolicy : std::uint8_t {
    Auto,
    Always,
    Never,
};

struct CliOptions {
    OutputMode m_mode = OutputMode::Cli;
    ColorPolicy m_color = ColorPolicy::Auto;
    bool m_quick = false;
    SpeedTestConfig m_config{};
};

[[nodiscard]] auto parse_cli(std::span<const std::string_view> args) -> Result<CliOptions>;
[[nodiscard]] auto format_help(std::string_view program_name) -> std::string;
[[nodiscard]] auto format_cli_summary(const TestResult& result, bool use_color) -> std::string;
[[nodiscard]] auto render_cli_progress(const Model& model) -> std::string;

} // namespace speedtest

#endif // CLI_HPP
