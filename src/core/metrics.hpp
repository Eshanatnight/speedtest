#ifndef METRICS_HPP
#define METRICS_HPP

#include "core/domain.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace speedtest {

inline constexpr double BITS_PER_BYTE = 8.0;
inline constexpr double BITS_PER_MEGABIT = 1'000'000.0;
inline constexpr double DEFAULT_DIAL_CEILING_MBPS = 1000.0;

struct QualityRating {
    std::string_view m_grade;
    std::string_view m_label;
};

struct BufferbloatRating {
    std::string_view m_grade;
    std::string_view m_label;
    double m_delta_ms = 0.0;
};

[[nodiscard]] constexpr auto compute_mbps(std::uint64_t bytes, double seconds) noexcept -> double {
    if (seconds <= 0.0) {
        return 0.0;
    }
    return (static_cast<double>(bytes) * BITS_PER_BYTE) / (seconds * BITS_PER_MEGABIT);
}

struct ChunkBounds {
    std::size_t m_default_bytes;
    std::size_t m_min_bytes;
    std::size_t m_max_bytes;
};

[[nodiscard]] constexpr auto
adaptive_chunk_bytes(double per_stream_mbps, double target_seconds, ChunkBounds bounds) noexcept -> std::size_t {
    if (per_stream_mbps <= 0.0 || target_seconds <= 0.0) {
        return bounds.m_default_bytes;
    }
    const double target_bytes = (per_stream_mbps * BITS_PER_MEGABIT * target_seconds) / BITS_PER_BYTE;
    if (target_bytes <= static_cast<double>(bounds.m_min_bytes)) {
        return bounds.m_min_bytes;
    }
    if (target_bytes >= static_cast<double>(bounds.m_max_bytes)) {
        return bounds.m_max_bytes;
    }
    return static_cast<std::size_t>(target_bytes);
}

[[nodiscard]] auto compute_latency_stats(std::span<const double> rtts_ms, std::size_t sent_count)
    -> std::optional<LatencyStats>;

[[nodiscard]] auto compute_transfer_stats(std::span<const TransferSample> samples,
                                          std::uint64_t total_bytes,
                                          double total_elapsed_s) -> TransferStats;

[[nodiscard]] auto resample_sparkline(std::span<const double> values, std::size_t width) -> std::vector<double>;

[[nodiscard]] auto nice_axis_max(double value) noexcept -> double;
[[nodiscard]] auto dial_ceiling_mbps(double peak_mbps) noexcept -> double;
[[nodiscard]] auto speed_gauge_ratio(double mbps) noexcept -> double;
[[nodiscard]] auto speed_gauge_ratio(double mbps, double ceiling_mbps) noexcept -> double;
[[nodiscard]] auto compute_histogram(std::span<const double> values, std::size_t bins, double min_val, double max_val)
    -> std::vector<std::size_t>;
[[nodiscard]] auto compute_quality_rating(const std::optional<LatencyStats>& latency,
                                          const std::optional<TransferStats>& download,
                                          const std::optional<TransferStats>& upload) noexcept
    -> std::optional<QualityRating>;
[[nodiscard]] auto compute_bufferbloat_rating(const std::optional<LatencyStats>& unloaded,
                                              const std::optional<LatencyStats>& download_loaded,
                                              const std::optional<LatencyStats>& upload_loaded) noexcept
    -> std::optional<BufferbloatRating>;

[[nodiscard]] auto format_speed(double mbps) -> std::string;
[[nodiscard]] auto format_speed_with_unit(double mbps, SpeedUnit unit) -> std::string;
[[nodiscard]] auto format_axis_speed(double mbps) -> std::string;
[[nodiscard]] auto format_axis_ms(double millis) -> std::string;
[[nodiscard]] auto format_bytes(std::uint64_t bytes) -> std::string;
[[nodiscard]] auto format_location(const Metadata& meta) -> std::string;
[[nodiscard]] auto format_utc_now() -> std::string;
[[nodiscard]] auto json_escape(std::string_view input) -> std::string;
[[nodiscard]] auto csv_escape(std::string_view input) -> std::string;
[[nodiscard]] auto format_json_result(const TestResult& result) -> std::string;
[[nodiscard]] auto format_csv_header() -> std::string_view;
[[nodiscard]] auto format_csv_row(const TestResult& result) -> std::string;

} // namespace speedtest

#endif // METRICS_HPP
