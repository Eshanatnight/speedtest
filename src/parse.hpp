#pragma once

#include "domain.hpp"

#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace speedtest {

[[nodiscard]] Result<CliOptions> parse_cli(std::span<const std::string_view> args);
[[nodiscard]] Result<std::string> validate_endpoint(std::string_view raw_url);
[[nodiscard]] Metadata parse_trace(std::string_view body);
[[nodiscard]] Metadata parse_meta_json(std::string_view body);
[[nodiscard]] Metadata merge_metadata(Metadata primary, const Metadata& fallback);
[[nodiscard]] std::optional<double> parse_server_timing_ms(std::string_view header_line);
[[nodiscard]] std::string format_help(std::string_view program_name);

} // namespace speedtest
