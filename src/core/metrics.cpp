#include "core/metrics.hpp"

#include "core/domain.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace speedtest {

static constexpr double PERCENT_SCALE = 100.0;
static constexpr double MEDIAN_QUANTILE = 0.50;
static constexpr double P95_QUANTILE = 0.95;
static constexpr double WARMUP_CAP_SECONDS = 1.5;
static constexpr double WARMUP_FRACTION = 0.20;
static constexpr double MIN_STEADY_WINDOW_SECONDS = 0.25;
static constexpr double UNITS_PER_KILO = 1000.0;
static constexpr double BYTES_PER_KIB_F = 1024.0;
static constexpr double BYTES_PER_MIB_F = BYTES_PER_KIB_F * BYTES_PER_KIB_F;
static constexpr double BYTES_PER_GIB_F = BYTES_PER_MIB_F * BYTES_PER_KIB_F;
static constexpr std::size_t JSON_ESCAPE_SLACK = 8;
static constexpr unsigned char ASCII_CONTROL_LIMIT = 0x20U;

[[nodiscard]] static auto percentile_sorted(std::span<const double> sorted, double quantile) noexcept -> double {
    if (sorted.empty()) {
        return 0.0;
    }
    if (sorted.size() == 1) {
        return sorted.front();
    }
    const double clamped = std::clamp(quantile, 0.0, 1.0);
    const double pos = clamped * static_cast<double>(sorted.size() - 1);
    const auto lower_idx = static_cast<std::size_t>(std::floor(pos));
    const auto upper_idx = std::min(lower_idx + 1, sorted.size() - 1);
    const double frac = pos - static_cast<double>(lower_idx);
    return std::lerp(sorted.subspan(lower_idx, 1).front(), sorted.subspan(upper_idx, 1).front(), frac);
}

auto compute_latency_stats(std::span<const double> rtts_ms, std::size_t sent_count) -> std::optional<LatencyStats> {
    auto valid = rtts_ms | std::views::filter([](double val) -> bool { return std::isfinite(val) && val >= 0.0; }) |
                 std::ranges::to<std::vector>();

    if (valid.empty()) {
        return std::nullopt;
    }

    const std::size_t received = valid.size();
    const std::size_t effective_sent = std::max(sent_count, received);
    const double loss_pct = effective_sent == 0 ? 0.0
                                                : (static_cast<double>(effective_sent - received) * PERCENT_SCALE) /
                                                      static_cast<double>(effective_sent);

    const double jitter_ms =
        received < 2 ? 0.0
                     : std::ranges::fold_left(std::views::iota(std::size_t{1}, received) |
                                                  std::views::transform([&valid](std::size_t idx) -> double {
                                                      return std::abs(valid.at(idx) - valid.at(idx - 1));
                                                  }),
                                              0.0, std::plus<>{}) /
                           static_cast<double>(received - 1);

    const double sum = std::ranges::fold_left(valid, 0.0, std::plus<>{});
    const double avg = sum / static_cast<double>(received);

    std::ranges::sort(valid);
    return LatencyStats{
        .m_min_ms = valid.front(),
        .m_avg_ms = avg,
        .m_median_ms = percentile_sorted(valid, MEDIAN_QUANTILE),
        .m_p95_ms = percentile_sorted(valid, P95_QUANTILE),
        .m_max_ms = valid.back(),
        .m_jitter_ms = jitter_ms,
        .m_sent = effective_sent,
        .m_received = received,
        .m_packet_loss_pct = loss_pct,
    };
}

auto compute_transfer_stats(std::span<const TransferSample> samples, std::uint64_t total_bytes, double total_elapsed_s)
    -> TransferStats {
    const double overall_mbps = compute_mbps(total_bytes, total_elapsed_s);
    if (samples.empty()) {
        return TransferStats{
            .m_mbps = overall_mbps,
            .m_peak_mbps = overall_mbps,
            .m_bytes = total_bytes,
            .m_elapsed_s = std::max(0.0, total_elapsed_s),
        };
    }

    const auto peak_it = std::ranges::max_element(samples, {}, &TransferSample::m_mbps);
    const double peak_mbps = peak_it != samples.end() ? std::max(peak_it->m_mbps, 0.0) : 0.0;

    // Exclude the initial TCP slow-start warmup (first 20% of duration, capped at 1.5s)
    // when enough steady-state window remains.
    const double warmup_cutoff_s = std::min(WARMUP_CAP_SECONDS, total_elapsed_s * WARMUP_FRACTION);
    const auto steady = samples | std::views::filter([warmup_cutoff_s](const TransferSample& sample) -> bool {
                            return sample.m_elapsed_s >= warmup_cutoff_s && std::isfinite(sample.m_mbps);
                        }) |
                        std::ranges::to<std::vector>();

    double measured_mbps = overall_mbps;
    if (steady.size() >= 2) {
        const auto& first = steady.front();
        const auto& last = steady.back();
        const double delta_s = last.m_elapsed_s - first.m_elapsed_s;
        if (delta_s > MIN_STEADY_WINDOW_SECONDS && last.m_bytes > first.m_bytes) {
            measured_mbps = compute_mbps(last.m_bytes - first.m_bytes, delta_s);
        }
    }

    return TransferStats{
        .m_mbps = measured_mbps,
        .m_peak_mbps = std::max(peak_mbps, measured_mbps),
        .m_bytes = total_bytes,
        .m_elapsed_s = std::max(0.0, total_elapsed_s),
    };
}

auto resample_sparkline(std::span<const double> values, std::size_t width) -> std::vector<double> {
    if (width == 0 || values.empty()) {
        return {};
    }
    if (values.size() <= width) {
        return values |
               std::views::transform([](double val) -> double { return std::isfinite(val) && val > 0.0 ? val : 0.0; }) |
               std::ranges::to<std::vector>();
    }

    return std::views::iota(std::size_t{0}, width) | std::views::transform([values, width](std::size_t bin) -> double {
               const std::size_t start = (bin * values.size()) / width;
               const std::size_t end = std::max(start + 1, ((bin + 1) * values.size()) / width);
               const auto slice = values.subspan(start, std::min(end, values.size()) - start);
               const double sum = std::ranges::fold_left(slice | std::views::transform([](double val) -> double {
                                                             return std::isfinite(val) && val > 0.0 ? val : 0.0;
                                                         }),
                                                         0.0, std::plus<>{});
               return sum / static_cast<double>(slice.size());
           }) |
           std::ranges::to<std::vector>();
}

auto format_speed(double mbps) -> std::string {
    if (!std::isfinite(mbps) || mbps < 0.0) {
        return "0.00 Mbps";
    }
    if (mbps >= UNITS_PER_KILO) {
        return std::format("{:.2f} Gbps", mbps / UNITS_PER_KILO);
    }
    if (mbps < 1.0 && mbps > 0.0) {
        return std::format("{:.0f} Kbps", mbps * UNITS_PER_KILO);
    }
    return std::format("{:.2f} Mbps", mbps);
}

auto format_speed_with_unit(double mbps, SpeedUnit unit) -> std::string {
    switch (unit) {
        case SpeedUnit::Auto: return format_speed(mbps);
        case SpeedUnit::Mbps:
            if (!std::isfinite(mbps) || mbps < 0.0) {
                return "0.00 Mbps";
            }
            return std::format("{:.2f} Mbps", mbps);
        case SpeedUnit::MBps:
            if (!std::isfinite(mbps) || mbps < 0.0) {
                return "0.00 MB/s";
            }
            return std::format("{:.2f} MB/s", mbps / BITS_PER_BYTE);
    }
    std::unreachable();
}

static constexpr double DECIMAL_BASE = 10.0;
static constexpr double GAUGE_KNEE_MBPS = 5.0;
static constexpr double DIAL_TIER_1_MBPS = 1000.0;
static constexpr double DIAL_TIER_2_MBPS = 2500.0;
static constexpr double DIAL_TIER_3_MBPS = 5000.0;
static constexpr double DIAL_TIER_4_MBPS = 10000.0;
static constexpr double WHOLE_NUMBER_TOLERANCE = 0.05;
static constexpr double AXIS_SMALL_THRESHOLD = 10.0;
static constexpr std::array<double, 8> NICE_STEPS = {1.0, 1.5, 2.0, 2.5, 3.0, 4.0, 5.0, 7.5};

// Quality rating scoring thresholds and weights
static constexpr double LAT_GREAT_MS = 15.0;
static constexpr double LAT_GOOD_MS = 30.0;
static constexpr double LAT_OK_MS = 60.0;
static constexpr double LAT_SLOW_MS = 120.0;
static constexpr int LAT_SCORE_GREAT = 30;
static constexpr int LAT_SCORE_GOOD = 25;
static constexpr int LAT_SCORE_OK = 18;
static constexpr int LAT_SCORE_SLOW = 10;
static constexpr int LAT_SCORE_POOR = 4;

static constexpr double JIT_GREAT_MS = 2.0;
static constexpr double JIT_GOOD_MS = 5.0;
static constexpr double JIT_OK_MS = 15.0;
static constexpr int JIT_SCORE_GREAT = 15;
static constexpr int JIT_SCORE_GOOD = 12;
static constexpr int JIT_SCORE_OK = 7;
static constexpr int JIT_SCORE_POOR = 2;

static constexpr double LOSS_GOOD_PCT = 1.0;
static constexpr double LOSS_OK_PCT = 5.0;
static constexpr int LOSS_SCORE_ZERO = 15;
static constexpr int LOSS_SCORE_LOW = 10;
static constexpr int LOSS_SCORE_MED = 5;

static constexpr double DL_TIER_1_MBPS = 250.0;
static constexpr double DL_TIER_2_MBPS = 100.0;
static constexpr double DL_TIER_3_MBPS = 50.0;
static constexpr double DL_TIER_4_MBPS = 25.0;
static constexpr double DL_TIER_5_MBPS = 10.0;
static constexpr int DL_SCORE_1 = 25;
static constexpr int DL_SCORE_2 = 21;
static constexpr int DL_SCORE_3 = 17;
static constexpr int DL_SCORE_4 = 12;
static constexpr int DL_SCORE_5 = 7;
static constexpr int DL_SCORE_POOR = 3;

static constexpr double UL_TIER_1_MBPS = 100.0;
static constexpr double UL_TIER_2_MBPS = 50.0;
static constexpr double UL_TIER_3_MBPS = 20.0;
static constexpr double UL_TIER_4_MBPS = 5.0;
static constexpr int UL_SCORE_1 = 15;
static constexpr int UL_SCORE_2 = 12;
static constexpr int UL_SCORE_3 = 9;
static constexpr int UL_SCORE_4 = 5;
static constexpr int UL_SCORE_POOR = 2;

static constexpr int MAX_SCORE_SCALE = 100;
static constexpr int MAX_SCORE_NO_UPLOAD = 85;
static constexpr int GRADE_A_PLUS_MIN = 90;
static constexpr int GRADE_A_MIN = 80;
static constexpr int GRADE_B_MIN = 68;
static constexpr int GRADE_C_MIN = 50;

static constexpr double BLOAT_A_PLUS_MS = 5.0;
static constexpr double BLOAT_A_MS = 30.0;
static constexpr double BLOAT_B_MS = 60.0;
static constexpr double BLOAT_C_MS = 200.0;
static constexpr double BLOAT_D_MS = 400.0;

[[nodiscard]] static auto score_latency(double avg_ms) noexcept -> int {
    if (avg_ms <= LAT_GREAT_MS) {
        return LAT_SCORE_GREAT;
    }
    if (avg_ms <= LAT_GOOD_MS) {
        return LAT_SCORE_GOOD;
    }
    if (avg_ms <= LAT_OK_MS) {
        return LAT_SCORE_OK;
    }
    if (avg_ms <= LAT_SLOW_MS) {
        return LAT_SCORE_SLOW;
    }
    return LAT_SCORE_POOR;
}

[[nodiscard]] static auto score_jitter(double jitter_ms) noexcept -> int {
    if (jitter_ms <= JIT_GREAT_MS) {
        return JIT_SCORE_GREAT;
    }
    if (jitter_ms <= JIT_GOOD_MS) {
        return JIT_SCORE_GOOD;
    }
    if (jitter_ms <= JIT_OK_MS) {
        return JIT_SCORE_OK;
    }
    return JIT_SCORE_POOR;
}

[[nodiscard]] static auto score_loss(double loss_pct) noexcept -> int {
    if (loss_pct <= 0.0) {
        return LOSS_SCORE_ZERO;
    }
    if (loss_pct <= LOSS_GOOD_PCT) {
        return LOSS_SCORE_LOW;
    }
    if (loss_pct <= LOSS_OK_PCT) {
        return LOSS_SCORE_MED;
    }
    return 0;
}

[[nodiscard]] static auto score_download(double mbps) noexcept -> int {
    if (mbps >= DL_TIER_1_MBPS) {
        return DL_SCORE_1;
    }
    if (mbps >= DL_TIER_2_MBPS) {
        return DL_SCORE_2;
    }
    if (mbps >= DL_TIER_3_MBPS) {
        return DL_SCORE_3;
    }
    if (mbps >= DL_TIER_4_MBPS) {
        return DL_SCORE_4;
    }
    if (mbps >= DL_TIER_5_MBPS) {
        return DL_SCORE_5;
    }
    return DL_SCORE_POOR;
}

[[nodiscard]] static auto score_upload(double mbps) noexcept -> int {
    if (mbps >= UL_TIER_1_MBPS) {
        return UL_SCORE_1;
    }
    if (mbps >= UL_TIER_2_MBPS) {
        return UL_SCORE_2;
    }
    if (mbps >= UL_TIER_3_MBPS) {
        return UL_SCORE_3;
    }
    if (mbps >= UL_TIER_4_MBPS) {
        return UL_SCORE_4;
    }
    return UL_SCORE_POOR;
}

auto nice_axis_max(double value) noexcept -> double {
    if (!std::isfinite(value) || value <= 0.0) {
        return 1.0;
    }
    const double exponent = std::floor(std::log10(value));
    const double base = std::pow(DECIMAL_BASE, exponent);
    const double normalized = value / base;
    for (const double step : NICE_STEPS) {
        if (normalized <= step) {
            return step * base;
        }
    }
    return DECIMAL_BASE * base;
}

auto dial_ceiling_mbps(double peak_mbps) noexcept -> double {
    if (!std::isfinite(peak_mbps) || peak_mbps <= DIAL_TIER_1_MBPS) {
        return DIAL_TIER_1_MBPS;
    }
    if (peak_mbps <= DIAL_TIER_2_MBPS) {
        return DIAL_TIER_2_MBPS;
    }
    if (peak_mbps <= DIAL_TIER_3_MBPS) {
        return DIAL_TIER_3_MBPS;
    }
    if (peak_mbps <= DIAL_TIER_4_MBPS) {
        return DIAL_TIER_4_MBPS;
    }
    return nice_axis_max(peak_mbps);
}

auto speed_gauge_ratio(double mbps) noexcept -> double {
    return speed_gauge_ratio(mbps, DEFAULT_DIAL_CEILING_MBPS);
}

auto speed_gauge_ratio(double mbps, double ceiling_mbps) noexcept -> double {
    if (!std::isfinite(mbps) || mbps <= 0.0 || !std::isfinite(ceiling_mbps) || ceiling_mbps <= 0.0) {
        return 0.0;
    }
    const double ratio = std::log1p(mbps / GAUGE_KNEE_MBPS) / std::log1p(ceiling_mbps / GAUGE_KNEE_MBPS);
    return std::clamp(ratio, 0.0, 1.0);
}

auto compute_histogram(std::span<const double> values,
                       std::size_t bins, // NOLINT(bugprone-easily-swappable-parameters)
                       double min_val,
                       double max_val) -> std::vector<std::size_t> {
    if (bins == 0) {
        return {};
    }
    std::vector<std::size_t> counts(bins, 0);
    if (values.empty()) {
        return counts;
    }
    const double span = max_val - min_val;
    for (const double val : values) {
        if (!std::isfinite(val)) {
            continue;
        }
        if (span <= 0.0) {
            ++counts.at(bins / 2);
            continue;
        }
        const double norm = std::clamp((val - min_val) / span, 0.0, 1.0);
        const auto idx = std::min(bins - 1, static_cast<std::size_t>(norm * static_cast<double>(bins)));
        ++counts.at(idx);
    }
    return counts;
}

auto compute_quality_rating(const std::optional<LatencyStats>& latency,
                            const std::optional<TransferStats>& download,
                            const std::optional<TransferStats>& upload) noexcept -> std::optional<QualityRating> {
    if (!latency || !download) {
        return std::nullopt;
    }

    int score = score_latency(latency->m_avg_ms) + score_jitter(latency->m_jitter_ms) +
                score_loss(latency->m_packet_loss_pct) + score_download(download->m_mbps);
    if (upload) {
        score += score_upload(upload->m_mbps);
    } else {
        score = (score * MAX_SCORE_SCALE) / MAX_SCORE_NO_UPLOAD;
    }

    if (score >= GRADE_A_PLUS_MIN) {
        return QualityRating{.m_grade = "A+", .m_label = "Excellent"};
    }
    if (score >= GRADE_A_MIN) {
        return QualityRating{.m_grade = "A", .m_label = "Great"};
    }
    if (score >= GRADE_B_MIN) {
        return QualityRating{.m_grade = "B", .m_label = "Good"};
    }
    if (score >= GRADE_C_MIN) {
        return QualityRating{.m_grade = "C", .m_label = "Fair"};
    }
    return QualityRating{.m_grade = "D", .m_label = "Poor"};
}

auto compute_bufferbloat_rating(const std::optional<LatencyStats>& unloaded,
                                const std::optional<LatencyStats>& download_loaded,
                                const std::optional<LatencyStats>& upload_loaded) noexcept
    -> std::optional<BufferbloatRating> {
    if (!unloaded || (!download_loaded && !upload_loaded)) {
        return std::nullopt;
    }
    double max_loaded = unloaded->m_avg_ms;
    if (download_loaded) {
        max_loaded = std::max(max_loaded, download_loaded->m_avg_ms);
    }
    if (upload_loaded) {
        max_loaded = std::max(max_loaded, upload_loaded->m_avg_ms);
    }
    const double delta = std::max(0.0, max_loaded - unloaded->m_avg_ms);
    if (delta <= BLOAT_A_PLUS_MS) {
        return BufferbloatRating{.m_grade = "A+", .m_label = "No bloat", .m_delta_ms = delta};
    }
    if (delta <= BLOAT_A_MS) {
        return BufferbloatRating{.m_grade = "A", .m_label = "Minimal bloat", .m_delta_ms = delta};
    }
    if (delta <= BLOAT_B_MS) {
        return BufferbloatRating{.m_grade = "B", .m_label = "Mild bloat", .m_delta_ms = delta};
    }
    if (delta <= BLOAT_C_MS) {
        return BufferbloatRating{.m_grade = "C", .m_label = "Moderate bloat", .m_delta_ms = delta};
    }
    if (delta <= BLOAT_D_MS) {
        return BufferbloatRating{.m_grade = "D", .m_label = "Heavy bloat", .m_delta_ms = delta};
    }
    return BufferbloatRating{.m_grade = "F", .m_label = "Severe bloat", .m_delta_ms = delta};
}

auto format_axis_speed(double mbps) -> std::string {
    if (!std::isfinite(mbps) || mbps <= 0.0) {
        return "0";
    }
    if (mbps >= UNITS_PER_KILO) {
        const double gbps = mbps / UNITS_PER_KILO;
        const bool is_whole = std::abs(gbps - std::round(gbps)) < WHOLE_NUMBER_TOLERANCE;
        return is_whole ? std::format("{:.0f}G", gbps) : std::format("{:.1f}G", gbps);
    }
    if (mbps < 1.0) {
        return std::format("{:.0f}K", mbps * UNITS_PER_KILO);
    }
    if (mbps < AXIS_SMALL_THRESHOLD) {
        const bool is_whole = std::abs(mbps - std::round(mbps)) < WHOLE_NUMBER_TOLERANCE;
        return is_whole ? std::format("{:.0f}", mbps) : std::format("{:.1f}", mbps);
    }
    return std::format("{:.0f}", mbps);
}

auto format_axis_ms(double millis) -> std::string {
    if (!std::isfinite(millis) || millis <= 0.0) {
        return "0";
    }
    if (millis < AXIS_SMALL_THRESHOLD) {
        const bool is_whole = std::abs(millis - std::round(millis)) < WHOLE_NUMBER_TOLERANCE;
        return is_whole ? std::format("{:.0f}", millis) : std::format("{:.1f}", millis);
    }
    return std::format("{:.0f}", millis);
}

auto format_bytes(std::uint64_t bytes) -> std::string {
    const auto byte_count = static_cast<double>(bytes);
    if (byte_count >= BYTES_PER_GIB_F) {
        return std::format("{:.2f} GiB", byte_count / BYTES_PER_GIB_F);
    }
    if (byte_count >= BYTES_PER_MIB_F) {
        return std::format("{:.1f} MiB", byte_count / BYTES_PER_MIB_F);
    }
    if (byte_count >= BYTES_PER_KIB_F) {
        return std::format("{:.1f} KiB", byte_count / BYTES_PER_KIB_F);
    }
    return std::format("{} B", bytes);
}

auto format_location(const Metadata& meta) -> std::string {
    std::string out;
    const auto append_part = [&out](std::string_view part) -> void {
        if (part.empty()) {
            return;
        }
        if (!out.empty()) {
            out += ", ";
        }
        out += part;
    };
    append_part(meta.m_city);
    append_part(meta.m_region);
    append_part(meta.m_country);
    if (!meta.m_colo.empty()) {
        out += out.empty() ? std::string{meta.m_colo} : std::format(" ({})", meta.m_colo);
    }
    return out.empty() ? "Unknown" : out;
}

auto format_utc_now() -> std::string {
    const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    return std::format("{:%Y-%m-%dT%H:%M:%SZ}", now);
}

auto csv_escape(std::string_view input) -> std::string {
    const bool needs_quote = input.contains(',') || input.contains('"') || input.contains('\n') || input.contains('\r');
    if (!needs_quote) {
        return std::string{input};
    }
    std::string out;
    out.reserve(input.size() + 2);
    out.push_back('"');
    for (const char chr : input) {
        if (chr == '"') {
            out += "\"\"";
        } else {
            out.push_back(chr);
        }
    }
    out.push_back('"');
    return out;
}

auto format_csv_header() -> std::string_view {
    return "timestamp,endpoint,streams,ip,isp,city,country,colo,http_version,"
           "ping_avg_ms,ping_jitter_ms,packet_loss_pct,download_mbps,download_peak_mbps,"
           "upload_mbps,upload_peak_mbps,quality_grade,bufferbloat_grade\n";
}

auto format_csv_row(const TestResult& result) -> std::string {
    const auto quality = compute_quality_rating(result.m_latency, result.m_download, result.m_upload);
    const auto bloat =
        compute_bufferbloat_rating(result.m_latency, result.m_download_loaded_latency, result.m_upload_loaded_latency);
    const auto fmt_opt = [](std::optional<double> val) -> std::string {
        return val ? std::format("{:.2f}", *val) : "";
    };
    return std::format(
        "{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{}\n", csv_escape(result.m_timestamp_utc),
        csv_escape(result.m_endpoint), result.m_streams, csv_escape(result.m_metadata.m_ip),
        csv_escape(result.m_metadata.m_isp), csv_escape(result.m_metadata.m_city),
        csv_escape(result.m_metadata.m_country), csv_escape(result.m_metadata.m_colo),
        csv_escape(result.m_metadata.m_http_version),
        fmt_opt(result.m_latency.transform([](const LatencyStats& lat) -> double { return lat.m_avg_ms; })),
        fmt_opt(result.m_latency.transform([](const LatencyStats& lat) -> double { return lat.m_jitter_ms; })),
        fmt_opt(result.m_latency.transform([](const LatencyStats& lat) -> double { return lat.m_packet_loss_pct; })),
        fmt_opt(result.m_download.transform([](const TransferStats& xfer) -> double { return xfer.m_mbps; })),
        fmt_opt(result.m_download.transform([](const TransferStats& xfer) -> double { return xfer.m_peak_mbps; })),
        fmt_opt(result.m_upload.transform([](const TransferStats& xfer) -> double { return xfer.m_mbps; })),
        fmt_opt(result.m_upload.transform([](const TransferStats& xfer) -> double { return xfer.m_peak_mbps; })),
        quality ? quality->m_grade : "", bloat ? bloat->m_grade : "");
}

auto json_escape(std::string_view input) -> std::string {
    std::string out;
    out.reserve(input.size() + JSON_ESCAPE_SLACK);
    for (const char chr : input) {
        const auto uch = static_cast<unsigned char>(chr);
        switch (chr) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (uch < ASCII_CONTROL_LIMIT) {
                    out += std::format("\\u{:04x}", static_cast<unsigned int>(uch));
                } else {
                    out.push_back(chr);
                }
                break;
        }
    }
    return out;
}

auto format_json_result(const TestResult& result) -> std::string {
    const auto format_lat_opt = [](const std::optional<LatencyStats>& opt) -> std::string {
        return opt
            .transform([](const LatencyStats& lat) -> std::string {
                return std::format(
                    "{{\"min_ms\":{:.2f},\"avg_ms\":{:.2f},\"median_ms\":{:.2f},\"p95_ms\":{:.2f},"
                    "\"max_ms\":{:.2f},\"jitter_ms\":{:.2f},\"sent\":{},\"received\":{},\"packet_loss_pct\":{:.2f}}}",
                    lat.m_min_ms, lat.m_avg_ms, lat.m_median_ms, lat.m_p95_ms, lat.m_max_ms, lat.m_jitter_ms,
                    lat.m_sent, lat.m_received, lat.m_packet_loss_pct);
            })
            .value_or("null");
    };
    const auto latency_json = format_lat_opt(result.m_latency);
    const auto dl_loaded_json = format_lat_opt(result.m_download_loaded_latency);
    const auto ul_loaded_json = format_lat_opt(result.m_upload_loaded_latency);
    const auto bloat_json =
        compute_bufferbloat_rating(result.m_latency, result.m_download_loaded_latency, result.m_upload_loaded_latency)
            .transform([](const BufferbloatRating& bloat) -> std::string {
                return std::format(R"({{"grade":"{}","label":"{}","delta_ms":{:.2f}}})", json_escape(bloat.m_grade),
                                   json_escape(bloat.m_label), bloat.m_delta_ms);
            })
            .value_or("null");

    const auto transfer_json = [](const std::optional<TransferStats>& stats) -> std::string {
        return stats
            .transform([](const TransferStats& xfer) -> std::string {
                return std::format(R"({{"mbps":{:.2f},"peak_mbps":{:.2f},"bytes":{},"elapsed_s":{:.2f}}})", xfer.m_mbps,
                                   xfer.m_peak_mbps, xfer.m_bytes, xfer.m_elapsed_s);
            })
            .value_or("null");
    };

    const auto quality_json = compute_quality_rating(result.m_latency, result.m_download, result.m_upload)
                                  .transform([](const QualityRating& rating) -> std::string {
                                      return std::format(R"({{"grade":"{}","label":"{}"}})",
                                                         json_escape(rating.m_grade), json_escape(rating.m_label));
                                  })
                                  .value_or("null");

    return std::format("{{\n"
                       "  \"schema_version\": 2,\n"
                       "  \"version\": \"{}\",\n"
                       "  \"timestamp\": \"{}\",\n"
                       "  \"endpoint\": \"{}\",\n"
                       "  \"streams\": {},\n"
                       "  \"metadata\": {{\n"
                       "    \"ip\": \"{}\",\n"
                       "    \"isp\": \"{}\",\n"
                       "    \"city\": \"{}\",\n"
                       "    \"region\": \"{}\",\n"
                       "    \"country\": \"{}\",\n"
                       "    \"colo\": \"{}\",\n"
                       "    \"server_ip\": \"{}\",\n"
                       "    \"http_version\": \"{}\",\n"
                       "    \"dns_ms\": {:.2f},\n"
                       "    \"tcp_connect_ms\": {:.2f},\n"
                       "    \"tls_handshake_ms\": {:.2f}\n"
                       "  }},\n"
                       "  \"quality\": {},\n"
                       "  \"latency\": {},\n"
                       "  \"download_loaded_latency\": {},\n"
                       "  \"upload_loaded_latency\": {},\n"
                       "  \"bufferbloat\": {},\n"
                       "  \"download\": {},\n"
                       "  \"upload\": {}\n"
                       "}}\n",
                       json_escape(VERSION), json_escape(result.m_timestamp_utc), json_escape(result.m_endpoint),
                       result.m_streams, json_escape(result.m_metadata.m_ip), json_escape(result.m_metadata.m_isp),
                       json_escape(result.m_metadata.m_city), json_escape(result.m_metadata.m_region),
                       json_escape(result.m_metadata.m_country), json_escape(result.m_metadata.m_colo),
                       json_escape(result.m_metadata.m_server_ip), json_escape(result.m_metadata.m_http_version),
                       result.m_metadata.m_dns_ms, result.m_metadata.m_tcp_connect_ms,
                       result.m_metadata.m_tls_handshake_ms, quality_json, latency_json, dl_loaded_json, ul_loaded_json,
                       bloat_json, transfer_json(result.m_download), transfer_json(result.m_upload));
}

} // namespace speedtest
