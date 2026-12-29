#ifndef PARSE_HPP
#define PARSE_HPP

#include "core/domain.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace speedtest {

struct StreamRequest {
    std::size_t m_stream_index = 0;
    std::size_t m_chunk_bytes = 0;
};

[[nodiscard]] auto validate_endpoint(std::string_view raw_url) -> Result<std::string>;
[[nodiscard]] auto backend_ping_url(const SpeedTestConfig& config) -> std::string;
[[nodiscard]] auto backend_trace_url(const SpeedTestConfig& config) -> std::optional<std::string>;
[[nodiscard]] auto backend_meta_url(const SpeedTestConfig& config) -> std::optional<std::string>;
[[nodiscard]] auto backend_download_url(const SpeedTestConfig& config, StreamRequest request) -> std::string;
[[nodiscard]] auto backend_upload_url(const SpeedTestConfig& config, StreamRequest request) -> std::string;
[[nodiscard]] auto parse_trace(std::string_view body) -> Metadata;
[[nodiscard]] auto parse_meta_json(std::string_view body) -> Metadata;
[[nodiscard]] auto merge_metadata(Metadata primary, const Metadata& fallback) -> Metadata;
[[nodiscard]] auto parse_server_timing_ms(std::string_view header_line) -> std::optional<double>;

} // namespace speedtest

#endif // PARSE_HPP
