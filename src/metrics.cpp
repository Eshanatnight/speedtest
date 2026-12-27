#include "metrics.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <ranges>

namespace speedtest {
namespace {

[[nodiscard]] double percentile_sorted(std::span<const double> sorted, double p) noexcept {
    if (sorted.empty()) {
        return 0.0;
    }
    if (sorted.size() == 1) {
        return sorted.front();
    }
    const double clamped = std::clamp(p, 0.0, 1.0);
    const double pos = clamped * static_cast<double>(sorted.size() - 1);
    const auto lo = static_cast<std::size_t>(std::floor(pos));
    const auto hi = std::min(lo + 1, sorted.size() - 1);
    const double frac = pos - static_cast<double>(lo);
    return std::lerp(sorted.subspan(lo, 1).front(), sorted.subspan(hi, 1).front(), frac);
}

} // namespace

std::optional<LatencyStats> compute_latency_stats(std::span<const double> rtts_ms, std::size_t sent_count) {
    auto valid = rtts_ms | std::views::filter([](double x) { return std::isfinite(x) && x >= 0.0; }) |
                 std::ranges::to<std::vector>();

    if (valid.empty()) {
        return std::nullopt;
    }

    const std::size_t received = valid.size();
    const std::size_t effective_sent = std::max(sent_count, received);
    const double loss_pct = effective_sent == 0 ? 0.0
                                                : (static_cast<double>(effective_sent - received) * 100.0) /
                                                      static_cast<double>(effective_sent);

    const double jitter_ms = received < 2
                                 ? 0.0
                                 : std::ranges::fold_left(std::views::iota(std::size_t{1}, received) |
                                                              std::views::transform([&valid](std::size_t i) {
                                                                  return std::abs(valid.at(i) - valid.at(i - 1));
                                                              }),
                                                          0.0, std::plus<>{}) /
                                       static_cast<double>(received - 1);

    const double sum = std::ranges::fold_left(valid, 0.0, std::plus<>{});
    const double avg = sum / static_cast<double>(received);

    std::ranges::sort(valid);
    return LatencyStats{
        .m_min_ms = valid.front(),
        .m_avg_ms = avg,
        .m_median_ms = percentile_sorted(valid, 0.50),
        .m_p95_ms = percentile_sorted(valid, 0.95),
        .m_max_ms = valid.back(),
        .m_jitter_ms = jitter_ms,
        .m_sent = effective_sent,
        .m_received = received,
        .m_packet_loss_pct = loss_pct,
    };
}

TransferStats
compute_transfer_stats(std::span<const TransferSample> samples, std::uint64_t total_bytes, double total_elapsed_s) {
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
    const double warmup_cutoff_s = std::min(1.5, total_elapsed_s * 0.20);
    const auto steady = samples | std::views::filter([warmup_cutoff_s](const TransferSample& s) {
                            return s.m_elapsed_s >= warmup_cutoff_s && std::isfinite(s.m_mbps);
                        }) |
                        std::ranges::to<std::vector>();

    double measured_mbps = overall_mbps;
    if (steady.size() >= 2) {
        const auto& first = steady.front();
        const auto& last = steady.back();
        const double delta_s = last.m_elapsed_s - first.m_elapsed_s;
        if (delta_s > 0.25 && last.m_bytes > first.m_bytes) {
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

std::vector<double> resample_sparkline(std::span<const double> values, std::size_t width) {
    if (width == 0 || values.empty()) {
        return {};
    }
    if (values.size() <= width) {
        return values | std::views::transform([](double v) { return std::isfinite(v) && v > 0.0 ? v : 0.0; }) |
               std::ranges::to<std::vector>();
    }

    return std::views::iota(std::size_t{0}, width) | std::views::transform([values, width](std::size_t bin) {
               const std::size_t start = (bin * values.size()) / width;
               const std::size_t end = std::max(start + 1, ((bin + 1) * values.size()) / width);
               const auto slice = values.subspan(start, std::min(end, values.size()) - start);
               const double sum = std::ranges::fold_left(
                   slice | std::views::transform([](double v) { return std::isfinite(v) && v > 0.0 ? v : 0.0; }), 0.0,
                   std::plus<>{});
               return sum / static_cast<double>(slice.size());
           }) |
           std::ranges::to<std::vector>();
}

std::string format_speed(double mbps) {
    if (!std::isfinite(mbps) || mbps < 0.0) {
        return "0.00 Mbps";
    }
    if (mbps >= 1000.0) {
        return std::format("{:.2f} Gbps", mbps / 1000.0);
    }
    if (mbps < 1.0 && mbps > 0.0) {
        return std::format("{:.0f} Kbps", mbps * 1000.0);
    }
    return std::format("{:.2f} Mbps", mbps);
}

std::string format_bytes(std::uint64_t bytes) {
    constexpr double KIB = 1024.0;
    constexpr double MIB = KIB * 1024.0;
    constexpr double GIB = MIB * 1024.0;
    const auto d = static_cast<double>(bytes);
    if (d >= GIB) {
        return std::format("{:.2f} GiB", d / GIB);
    }
    if (d >= MIB) {
        return std::format("{:.1f} MiB", d / MIB);
    }
    if (d >= KIB) {
        return std::format("{:.1f} KiB", d / KIB);
    }
    return std::format("{} B", bytes);
}

std::string format_location(const Metadata& meta) {
    std::string out;
    const auto append_part = [&out](std::string_view part) {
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

std::string json_escape(std::string_view input) {
    std::string out;
    out.reserve(input.size() + 8);
    for (char ch : input) {
        const auto uch = static_cast<unsigned char>(ch);
        switch (ch) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (uch < 0x20U) {
                    out += std::format("\\u{:04x}", static_cast<unsigned int>(uch));
                } else {
                    out.push_back(ch);
                }
                break;
        }
    }
    return out;
}

std::string format_json_result(const TestResult& result) {
    const auto latency_json =
        result.m_latency
            .transform([](const LatencyStats& l) {
                return std::format(
                    "{{\"min_ms\":{:.2f},\"avg_ms\":{:.2f},\"median_ms\":{:.2f},\"p95_ms\":{:.2f},"
                    "\"max_ms\":{:.2f},\"jitter_ms\":{:.2f},\"sent\":{},\"received\":{},\"packet_loss_pct\":{:.2f}}}",
                    l.m_min_ms, l.m_avg_ms, l.m_median_ms, l.m_p95_ms, l.m_max_ms, l.m_jitter_ms, l.m_sent,
                    l.m_received, l.m_packet_loss_pct);
            })
            .value_or("null");

    const auto transfer_json = [](const std::optional<TransferStats>& stats) -> std::string {
        return stats
            .transform([](const TransferStats& s) {
                return std::format(R"({{"mbps":{:.2f},"peak_mbps":{:.2f},"bytes":{},"elapsed_s":{:.2f}}})", s.m_mbps,
                                   s.m_peak_mbps, s.m_bytes, s.m_elapsed_s);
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

std::string format_cli_summary(const TestResult& result, bool use_color) {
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
        const auto& l = *result.m_latency;
        out += std::format("  {}Latency  :{} {}{:.2f} ms{}  {}(min {:.2f} | med {:.2f} | p95 {:.2f} | max {:.2f} | "
                           "jitter {:.2f} | loss {:.1f}%){}\n",
                           dim, reset, yellow, l.m_avg_ms, reset, dim, l.m_min_ms, l.m_median_ms, l.m_p95_ms,
                           l.m_max_ms, l.m_jitter_ms, l.m_packet_loss_pct, reset);
    } else {
        out += std::format("  {}Latency  :{} N/A\n", dim, reset);
    }

    if (result.m_download) {
        const auto& d = *result.m_download;
        out += std::format("  {}Download :{} {}{}{}  {}(peak {} | {} in {:.2f}s){}\n", dim, reset, green,
                           format_speed(d.m_mbps), reset, dim, format_speed(d.m_peak_mbps), format_bytes(d.m_bytes),
                           d.m_elapsed_s, reset);
    } else {
        out += std::format("  {}Download :{} N/A\n", dim, reset);
    }

    if (result.m_upload) {
        const auto& u = *result.m_upload;
        out += std::format("  {}Upload   :{} {}{}{}  {}(peak {} | {} in {:.2f}s){}\n", dim, reset, magenta,
                           format_speed(u.m_mbps), reset, dim, format_speed(u.m_peak_mbps), format_bytes(u.m_bytes),
                           u.m_elapsed_s, reset);
    } else {
        out += std::format("  {}Upload   :{} N/A\n", dim, reset);
    }

    return out;
}

} // namespace speedtest
