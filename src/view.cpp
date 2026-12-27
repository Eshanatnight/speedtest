#include "view.hpp"

#include "domain.hpp"
#include "metrics.hpp"

#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/color.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace speedtest {

static constexpr std::array<std::string_view, 10> SPINNER_FRAMES = {
    "⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏",
};
static constexpr int RANK_DONE = 5;
static constexpr double PROGRESS_META = 0.06;
static constexpr double PROGRESS_PING_START = 0.08;
static constexpr double PROGRESS_PING_SPAN = 0.14;
static constexpr double PROGRESS_DOWNLOAD_START = 0.22;
static constexpr double PROGRESS_DOWNLOAD_SPAN = 0.39;
static constexpr double PROGRESS_UPLOAD_START = 0.61;
static constexpr double PROGRESS_UPLOAD_SPAN = 0.39;
static constexpr double PERCENT_SCALE = 100.0;
static constexpr int TRANSFER_CHART_HEIGHT = 3;
static constexpr int LATENCY_CHART_HEIGHT = 2;
static constexpr int MAX_TUI_WIDTH = 96;
static constexpr std::size_t CLI_BAR_WIDTH = 22;
static constexpr std::size_t UTF8_BLOCK_BYTES = 3;

[[nodiscard]] static constexpr auto is_running(Phase phase) noexcept -> bool {
    return phase == Phase::Metadata || phase == Phase::Ping || phase == Phase::Download || phase == Phase::Upload;
}

[[nodiscard]] static constexpr auto phase_rank(Phase phase) noexcept -> int {
    switch (phase) {
        case Phase::Idle: return 0;
        case Phase::Metadata: return 1;
        case Phase::Ping: return 2;
        case Phase::Download: return 3;
        case Phase::Upload: return 4;
        case Phase::Complete: return RANK_DONE;
        case Phase::Failed: return -1;
        case Phase::Cancelled: return -2;
    }
    std::unreachable();
}

[[nodiscard]] static auto overall_progress(const Model& model) noexcept -> double {
    switch (model.m_phase) {
        case Phase::Idle: return 0.0;
        case Phase::Metadata: return PROGRESS_META;
        case Phase::Ping: {
            const double frac = model.m_pings_total == 0 ? 0.0
                                                         : static_cast<double>(model.m_pings_sent) /
                                                               static_cast<double>(model.m_pings_total);
            return PROGRESS_PING_START + (std::clamp(frac, 0.0, 1.0) * PROGRESS_PING_SPAN);
        }
        case Phase::Download:
            return PROGRESS_DOWNLOAD_START + (std::clamp(model.m_download_progress, 0.0, 1.0) * PROGRESS_DOWNLOAD_SPAN);
        case Phase::Upload:
            return PROGRESS_UPLOAD_START + (std::clamp(model.m_upload_progress, 0.0, 1.0) * PROGRESS_UPLOAD_SPAN);
        case Phase::Complete: return 1.0;
        case Phase::Failed:
        case Phase::Cancelled:
            return std::clamp(PROGRESS_DOWNLOAD_START + (model.m_download_progress * PROGRESS_DOWNLOAD_SPAN) +
                                  (model.m_upload_progress * PROGRESS_UPLOAD_SPAN),
                              0.0, 1.0);
    }
    std::unreachable();
}

[[nodiscard]] static auto maybe_color(ftxui::Color tint, bool use_color) -> ftxui::Decorator {
    if (!use_color) {
        return [](ftxui::Element elem) -> ftxui::Element { return elem; };
    }
    return ftxui::color(tint);
}

[[nodiscard]] static auto colored_text(const std::string& value, ftxui::Color tint, bool use_color) -> ftxui::Element {
    return ftxui::text(value) | maybe_color(tint, use_color);
}

[[nodiscard]] static auto status_color_for(Phase phase) noexcept -> ftxui::Color {
    switch (phase) {
        case Phase::Complete: return ftxui::Color::GreenLight;
        case Phase::Failed: return ftxui::Color::RedLight;
        case Phase::Cancelled: return ftxui::Color::YellowLight;
        case Phase::Download: return ftxui::Color::GreenLight;
        case Phase::Upload: return ftxui::Color::MagentaLight;
        default: return ftxui::Color::CyanLight;
    }
}

[[nodiscard]] static auto make_graph_fn(std::vector<double> series) -> ftxui::GraphFunction {
    return [data = std::move(series)](int width, int height) -> std::vector<int> {
        if (width <= 0 || height <= 0) {
            return {};
        }
        const auto chart_width = static_cast<std::size_t>(width);
        if (data.empty()) {
            std::vector<int> zeros(chart_width, 0);
            return zeros;
        }
        const auto binned = resample_sparkline(data, chart_width);
        const auto max_it = std::ranges::max_element(binned);
        const double peak = max_it != binned.end() ? *max_it : 0.0;
        if (peak <= 0.0) {
            std::vector<int> zeros(chart_width, 0);
            return zeros;
        }

        std::vector<int> out;
        out.reserve(chart_width);
        const auto scale = static_cast<double>(height - 1);
        for (const double val : binned) {
            const double norm = std::clamp(val / peak, 0.0, 1.0);
            out.push_back(static_cast<int>(std::llround(norm * scale)));
        }
        if (out.size() < chart_width) {
            out.resize(chart_width, out.back());
        }
        return out;
    };
}

[[nodiscard]] static auto render_stepper(Phase phase, bool use_color) -> ftxui::Element {
    constexpr std::array<std::pair<int, std::string_view>, 5> STEPS = {
        {
            {1, "Meta"},
            {2, "Ping"},
            {3, "Download"},
            {4, "Upload"},
            {RANK_DONE, "Done"},
        },
    };

    const int current = phase_rank(phase);
    ftxui::Elements items;
    bool first = true;
    for (const auto [rank, label] : STEPS) {
        if (!first) {
            items.push_back(ftxui::text("  ›  ") | ftxui::dim);
        }
        first = false;
        if (current > rank || current == RANK_DONE) {
            items.push_back(colored_text(std::format("● {}", label), ftxui::Color::GreenLight, use_color));
        } else if (current == rank) {
            items.push_back(colored_text(std::format("◉ {}", label), ftxui::Color::CyanLight, use_color) | ftxui::bold);
        } else {
            items.push_back(ftxui::text(std::format("○ {}", label)) | ftxui::dim);
        }
    }
    return ftxui::hbox(std::move(items)) | ftxui::center;
}

[[nodiscard]] static auto render_transfer_card(std::string_view title,
                                               ftxui::Color accent,
                                               const std::string& headline,
                                               const std::string& detail,
                                               std::vector<double> series,
                                               bool use_color) -> ftxui::Element {
    const auto chart = series.empty()
                           ? (ftxui::text("awaiting samples...") | ftxui::dim | ftxui::center |
                              ftxui::size(ftxui::HEIGHT, ftxui::EQUAL, TRANSFER_CHART_HEIGHT))
                           : (ftxui::graph(make_graph_fn(std::move(series))) | maybe_color(accent, use_color) |
                              ftxui::size(ftxui::HEIGHT, ftxui::EQUAL, TRANSFER_CHART_HEIGHT));

    return ftxui::vbox({
               ftxui::hbox({
                   colored_text(std::string{title}, accent, use_color) | ftxui::bold,
                   ftxui::filler(),
                   ftxui::text(headline) | ftxui::bold,
               }),
               chart | ftxui::flex,
               ftxui::text(detail) | ftxui::dim | ftxui::center,
           }) |
           ftxui::borderRounded | ftxui::flex;
}

[[nodiscard]] static auto render_latency_card(const Model& model) -> ftxui::Element {
    const bool use_color = model.m_use_color;
    const std::string headline =
        model.m_latency
            .transform([](const LatencyStats& lat) -> std::string { return std::format("{:.2f} ms", lat.m_avg_ms); })
            .value_or(model.m_phase == Phase::Ping ? "probing..." : "—");

    const std::string detail =
        model.m_latency
            .transform([](const LatencyStats& lat) -> std::string {
                return std::format("min {:.1f} | med {:.1f} | p95 {:.1f} | max {:.1f} | jit {:.2f} | loss {:.1f}%",
                                   lat.m_min_ms, lat.m_median_ms, lat.m_p95_ms, lat.m_max_ms, lat.m_jitter_ms,
                                   lat.m_packet_loss_pct);
            })
            .value_or(std::format("{}/{} probes completed", model.m_pings_sent, model.m_pings_total));

    const auto chart = model.m_ping_samples_ms.empty()
                           ? (ftxui::text("awaiting latency probes...") | ftxui::dim | ftxui::center |
                              ftxui::size(ftxui::HEIGHT, ftxui::EQUAL, LATENCY_CHART_HEIGHT))
                           : (ftxui::graph(make_graph_fn(model.m_ping_samples_ms)) |
                              maybe_color(ftxui::Color::YellowLight, use_color) |
                              ftxui::size(ftxui::HEIGHT, ftxui::EQUAL, LATENCY_CHART_HEIGHT));

    return ftxui::vbox({
               ftxui::hbox({
                   colored_text("LATENCY", ftxui::Color::YellowLight, use_color) | ftxui::bold,
                   ftxui::filler(),
                   ftxui::text(headline) | ftxui::bold,
               }),
               chart,
               ftxui::text(detail) | ftxui::dim | ftxui::center,
           }) |
           ftxui::borderRounded;
}

[[nodiscard]] static auto render_metadata_row(const Model& model) -> ftxui::Element {
    const auto kv_item = [&](std::string_view label, const std::string& value) -> ftxui::Element {
        return ftxui::hbox({
            ftxui::text(std::format("{}: ", label)) | ftxui::dim,
            ftxui::text(value),
        });
    };

    const std::string ip_text = model.m_metadata.m_ip.empty() ? "discovering..." : model.m_metadata.m_ip;
    const std::string isp_text = model.m_metadata.m_isp.empty() ? "—" : model.m_metadata.m_isp;
    const std::string loc_text = format_location(model.m_metadata);

    return ftxui::vbox({
        ftxui::hbox({
            kv_item("IP", ip_text),
            ftxui::filler(),
            kv_item("Location", loc_text),
            ftxui::filler(),
            kv_item("Streams", std::format("{}", model.m_config.m_stream_count)),
        }),
        ftxui::hbox({
            kv_item("ISP", isp_text),
            ftxui::filler(),
            kv_item("Endpoint", model.m_config.m_endpoint),
        }),
    });
}

[[nodiscard]] static auto status_icon(const Model& model) -> std::string_view {
    if (is_running(model.m_phase)) {
        return SPINNER_FRAMES.at(model.m_frame % SPINNER_FRAMES.size());
    }
    switch (model.m_phase) {
        case Phase::Complete: return "✓";
        case Phase::Failed: return "✗";
        default: return "•";
    }
}

auto render_tui(const Model& model) -> ftxui::Element {
    const bool use_color = model.m_use_color;
    const ftxui::Color status_color = status_color_for(model.m_phase);
    const std::string_view spinner = status_icon(model);

    const double prog = overall_progress(model);

    const auto dl_series = model.m_download_samples |
                           std::views::transform([](const TransferSample& sample) -> double { return sample.m_mbps; }) |
                           std::ranges::to<std::vector>();
    const double dl_shown =
        model.m_phase == Phase::Download
            ? model.m_download_current_mbps
            : model.m_download.transform([](const TransferStats& stats) -> double { return stats.m_mbps; })
                  .value_or(0.0);
    const std::string dl_headline =
        (model.m_download || model.m_phase == Phase::Download) ? format_speed(dl_shown) : "—";
    const std::string dl_detail =
        model.m_download
            .transform([](const TransferStats& stats) -> std::string {
                return std::format("peak {}  |  {} in {:.1f}s", format_speed(stats.m_peak_mbps),
                                   format_bytes(stats.m_bytes), stats.m_elapsed_s);
            })
            .value_or("waiting");

    const auto ul_series = model.m_upload_samples |
                           std::views::transform([](const TransferSample& sample) -> double { return sample.m_mbps; }) |
                           std::ranges::to<std::vector>();
    const double ul_shown =
        model.m_phase == Phase::Upload
            ? model.m_upload_current_mbps
            : model.m_upload.transform([](const TransferStats& stats) -> double { return stats.m_mbps; }).value_or(0.0);
    const std::string ul_headline = (model.m_upload || model.m_phase == Phase::Upload) ? format_speed(ul_shown) : "—";
    const std::string ul_detail =
        model.m_upload
            .transform([](const TransferStats& stats) -> std::string {
                return std::format("peak {}  |  {} in {:.1f}s", format_speed(stats.m_peak_mbps),
                                   format_bytes(stats.m_bytes), stats.m_elapsed_s);
            })
            .value_or("waiting");

    ftxui::Elements body{
        ftxui::hbox({
            colored_text("speedtest", ftxui::Color::CyanLight, use_color) | ftxui::bold,
            ftxui::text(std::format("  v{}", VERSION)) | ftxui::dim,
            ftxui::filler(),
            colored_text(std::format("{} {}", spinner, phase_label(model.m_phase)), status_color, use_color) |
                ftxui::bold,
        }),
        ftxui::separator(),
        render_metadata_row(model),
        ftxui::separator(),
        render_stepper(model.m_phase, use_color),
        ftxui::hbox({
            ftxui::gauge(static_cast<float>(prog)) | maybe_color(status_color, use_color) | ftxui::flex,
            ftxui::text(std::format(" {:3.0f}%", prog * PERCENT_SCALE)) | ftxui::bold,
        }),
        render_latency_card(model),
        ftxui::hbox({
            render_transfer_card("DOWNLOAD", ftxui::Color::GreenLight, dl_headline, dl_detail, dl_series, use_color),
            ftxui::text(" "),
            render_transfer_card("UPLOAD", ftxui::Color::MagentaLight, ul_headline, ul_detail, ul_series, use_color),
        }),
    };

    if (model.m_error) {
        body.push_back(ftxui::hbox({
                           colored_text("Error: ", ftxui::Color::RedLight, use_color) | ftxui::bold,
                           ftxui::text(model.m_error->m_message),
                       }) |
                       ftxui::borderRounded | maybe_color(ftxui::Color::RedLight, use_color));
    }

    body.push_back(ftxui::separator());
    body.push_back(ftxui::hbox({
        ftxui::text("[r / Enter]") | ftxui::bold,
        ftxui::text(" Rerun    "),
        ftxui::text("[q / Esc]") | ftxui::bold,
        ftxui::text(" Quit"),
        ftxui::filler(),
        ftxui::text(std::format("run #{}", model.m_run_id)) | ftxui::dim,
    }));

    return ftxui::vbox(std::move(body)) | ftxui::borderRounded |
           ftxui::size(ftxui::WIDTH, ftxui::LESS_THAN, MAX_TUI_WIDTH) | ftxui::center;
}

auto render_cli_progress(const Model& model) -> std::string {
    const std::string_view reset = model.m_use_color ? "\x1b[0m" : "";
    const std::string_view accent = model.m_use_color ? "\x1b[36m" : "";
    const std::string_view yellow = model.m_use_color ? "\x1b[33m" : "";
    const std::string_view green = model.m_use_color ? "\x1b[32m" : "";
    const std::string_view magenta = model.m_use_color ? "\x1b[35m" : "";
    const auto spin = SPINNER_FRAMES.at(model.m_frame % SPINNER_FRAMES.size());

    const auto make_bar = [](double ratio, std::size_t width) -> std::string {
        const double clamped = std::clamp(std::isfinite(ratio) ? ratio : 0.0, 0.0, 1.0);
        const auto filled = static_cast<std::size_t>(std::llround(clamped * static_cast<double>(width)));
        std::string out;
        out.reserve(width * UTF8_BLOCK_BYTES);
        for (std::size_t idx = 0; idx < filled; ++idx) {
            out += "█";
        }
        for (std::size_t idx = filled; idx < width; ++idx) {
            out += "░";
        }
        return out;
    };

    switch (model.m_phase) {
        case Phase::Metadata: return std::format("{}{}{} Discovering server...", accent, spin, reset);
        case Phase::Ping: {
            const auto avg = model.m_latency
                                 .transform([](const LatencyStats& lat) -> std::string {
                                     return std::format("{:.2f} ms", lat.m_avg_ms);
                                 })
                                 .value_or("...");
            return std::format("{}{}{} Latency  [{}/{}] avg {}", yellow, spin, reset, model.m_pings_sent,
                               model.m_pings_total, avg);
        }
        case Phase::Download:
            return std::format("{}{}{} Download [{}] {:3.0f}%  {} ({})", green, spin, reset,
                               make_bar(model.m_download_progress, CLI_BAR_WIDTH),
                               model.m_download_progress * PERCENT_SCALE, format_speed(model.m_download_current_mbps),
                               format_bytes(model.m_download_bytes));
        case Phase::Upload:
            return std::format("{}{}{} Upload   [{}] {:3.0f}%  {} ({})", magenta, spin, reset,
                               make_bar(model.m_upload_progress, CLI_BAR_WIDTH),
                               model.m_upload_progress * PERCENT_SCALE, format_speed(model.m_upload_current_mbps),
                               format_bytes(model.m_upload_bytes));
        case Phase::Idle:
        case Phase::Complete:
        case Phase::Failed:
        case Phase::Cancelled: return std::string{phase_label(model.m_phase)};
    }
    std::unreachable();
}

} // namespace speedtest
