#include "metrics.hpp"

#include "domain.hpp"

#include <algorithm>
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
    const auto latency_json =
        result.m_latency
            .transform([](const LatencyStats& lat) -> std::string {
                return std::format(
                    "{{\"min_ms\":{:.2f},\"avg_ms\":{:.2f},\"median_ms\":{:.2f},\"p95_ms\":{:.2f},"
                    "\"max_ms\":{:.2f},\"jitter_ms\":{:.2f},\"sent\":{},\"received\":{},\"packet_loss_pct\":{:.2f}}}",
                    lat.m_min_ms, lat.m_avg_ms, lat.m_median_ms, lat.m_p95_ms, lat.m_max_ms, lat.m_jitter_ms,
                    lat.m_sent, lat.m_received, lat.m_packet_loss_pct);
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

    return std::format("{{\n"
                       "  \"version\": \"{}\",\n"
                       "  \"endpoint\": \"{}\",\n"
                       "  \"streams\": {},\n"
                       "  \"metadata\": {{\n"
                       "    \"ip\": \"{}\",\n"
                       "    \"isp\": \"{}\",\n"
                       "    \"city\": \"{}\",\n"
                       "    \"region\": \"{}\",\n"
                       "    \"country\": \"{}\",\n"
                       "    \"colo\": \"{}\"\n"
                       "  }},\n"
                       "  \"latency\": {},\n"
                       "  \"download\": {},\n"
                       "  \"upload\": {}\n"
                       "}}\n",
                       json_escape(VERSION), json_escape(result.m_endpoint), result.m_streams,
                       json_escape(result.m_metadata.m_ip), json_escape(result.m_metadata.m_isp),
                       json_escape(result.m_metadata.m_city), json_escape(result.m_metadata.m_region),
                       json_escape(result.m_metadata.m_country), json_escape(result.m_metadata.m_colo), latency_json,
                       transfer_json(result.m_download), transfer_json(result.m_upload));
}

auto format_cli_summary(const TestResult& result, bool use_color) -> std::string {
    const std::string_view reset = use_color ? "\x1b[0m" : "";
    const std::string_view bold = use_color ? "\x1b[1m" : "";
    const std::string_view dim = use_color ? "\x1b[2m" : "";
    const std::string_view green = use_color ? "\x1b[32m" : "";
    const std::string_view magenta = use_color ? "\x1b[35m" : "";
    const std::string_view yellow = use_color ? "\x1b[33m" : "";

    std::string out;
    out += std::format("{}speedtest v{}{}\n", bold, VERSION, reset);
    out += std::format("  {}Endpoint :{} {}\n", dim, reset, result.m_endpoint);
    if (!result.m_metadata.m_ip.empty()) {
        out += std::format("  {}IP       :{} {}\n", dim, reset, result.m_metadata.m_ip);
    }
    if (!result.m_metadata.m_isp.empty()) {
        out += std::format("  {}ISP      :{} {}\n", dim, reset, result.m_metadata.m_isp);
    }
    out += std::format("  {}Location :{} {}\n", dim, reset, format_location(result.m_metadata));
    out += std::format("  {}Streams  :{} {}\n\n", dim, reset, result.m_streams);

    if (result.m_latency) {
        const auto& lat = *result.m_latency;
        out += std::format("  {}Latency  :{} {}{:.2f} ms{}  {}(min {:.2f} | med {:.2f} | p95 {:.2f} | max {:.2f} | "
                           "jitter {:.2f} | loss {:.1f}%){}\n",
                           dim, reset, yellow, lat.m_avg_ms, reset, dim, lat.m_min_ms, lat.m_median_ms, lat.m_p95_ms,
                           lat.m_max_ms, lat.m_jitter_ms, lat.m_packet_loss_pct, reset);
    } else {
        out += std::format("  {}Latency  :{} N/A\n", dim, reset);
    }

    if (result.m_download) {
        const auto& down = *result.m_download;
        out += std::format("  {}Download :{} {}{}{}  {}(peak {} | {} in {:.2f}s){}\n", dim, reset, green,
                           format_speed(down.m_mbps), reset, dim, format_speed(down.m_peak_mbps),
                           format_bytes(down.m_bytes), down.m_elapsed_s, reset);
    } else {
        out += std::format("  {}Download :{} N/A\n", dim, reset);
    }

    if (result.m_upload) {
        const auto& upl = *result.m_upload;
        out += std::format("  {}Upload   :{} {}{}{}  {}(peak {} | {} in {:.2f}s){}\n", dim, reset, magenta,
                           format_speed(upl.m_mbps), reset, dim, format_speed(upl.m_peak_mbps),
                           format_bytes(upl.m_bytes), upl.m_elapsed_s, reset);
    } else {
        out += std::format("  {}Upload   :{} N/A\n", dim, reset);
    }

    return out;
}

} // namespace speedtest
