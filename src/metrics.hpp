#pragma once

#include "domain.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace speedtest {

[[nodiscard]] constexpr double compute_mbps(std::uint64_t bytes, double seconds) noexcept {
    if (seconds <= 0.0) {
        return 0.0;
    }
    return (static_cast<double>(bytes) * 8.0) / (seconds * 1'000'000.0);
}

[[nodiscard]] std::optional<LatencyStats> compute_latency_stats(std::span<const double> rtts_ms,
                                                                std::size_t sent_count);

[[nodiscard]] TransferStats
compute_transfer_stats(std::span<const TransferSample> samples, std::uint64_t total_bytes, double total_elapsed_s);

[[nodiscard]] std::vector<double> resample_sparkline(std::span<const double> values, std::size_t width);

[[nodiscard]] std::string format_speed(double mbps);
[[nodiscard]] std::string format_bytes(std::uint64_t bytes);
[[nodiscard]] std::string format_location(const Metadata& meta);
[[nodiscard]] std::string json_escape(std::string_view input);
[[nodiscard]] std::string format_json_result(const TestResult& result);
[[nodiscard]] std::string format_cli_summary(const TestResult& result, bool use_color);

} // namespace speedtest
