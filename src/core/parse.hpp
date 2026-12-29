#ifndef PARSE_HPP
#define PARSE_HPP

#include "core/domain.hpp"

#include <optional>
#include <string>
#include <string_view>

namespace speedtest {

[[nodiscard]] auto validate_endpoint(std::string_view raw_url) -> Result<std::string>;
[[nodiscard]] auto parse_trace(std::string_view body) -> Metadata;
[[nodiscard]] auto parse_meta_json(std::string_view body) -> Metadata;
[[nodiscard]] auto merge_metadata(Metadata primary, const Metadata& fallback) -> Metadata;
[[nodiscard]] auto parse_server_timing_ms(std::string_view header_line) -> std::optional<double>;

} // namespace speedtest

#endif // PARSE_HPP
