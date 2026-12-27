#include "view.hpp"

#include "metrics.hpp"

#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/color.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace speedtest {
namespace {

constexpr std::array<std::string_view, 10> SPINNER_FRAMES = {
    "⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏",
};

[[nodiscard]] constexpr bool is_running(Phase phase) noexcept {
    return phase == Phase::Metadata || phase == Phase::Ping || phase == Phase::Download || phase == Phase::Upload;
}

[[nodiscard]] constexpr int phase_rank(Phase phase) noexcept {
    switch (phase) {
        case Phase::Idle: return 0;
        case Phase::Metadata: return 1;
        case Phase::Ping: return 2;
        case Phase::Download: return 3;
        case Phase::Upload: return 4;
        case Phase::Complete: return 5;
        case Phase::Failed: return -1;
        case Phase::Cancelled: return -2;
    }
    std::unreachable();
}

[[nodiscard]] double overall_progress(const Model& m) noexcept {
    switch (m.m_phase) {
        case Phase::Idle: return 0.0;
        case Phase::Metadata: return 0.06;
        case Phase::Ping: {
            const double frac =
                m.m_pings_total == 0 ? 0.0 : static_cast<double>(m.m_pings_sent) / static_cast<double>(m.m_pings_total);
            return 0.08 + (std::clamp(frac, 0.0, 1.0) * 0.14);
        }
        case Phase::Download: return 0.22 + (std::clamp(m.m_download_progress, 0.0, 1.0) * 0.39);
        case Phase::Upload: return 0.61 + (std::clamp(m.m_upload_progress, 0.0, 1.0) * 0.39);
        case Phase::Complete: return 1.0;
        case Phase::Failed:
        case Phase::Cancelled:
            return std::clamp(0.22 + (m.m_download_progress * 0.39) + (m.m_upload_progress * 0.39), 0.0, 1.0);
    }
    std::unreachable();
}

[[nodiscard]] ftxui::Decorator maybe_color(ftxui::Color c, bool use_color) {
    if (!use_color) {
        return [](ftxui::Element e) { return e; };
    }
    return ftxui::color(c);
}

[[nodiscard]] ftxui::Element colored_text(const std::string& value, ftxui::Color c, bool use_color) {
    return ftxui::text(value) | maybe_color(c, use_color);
}

[[nodiscard]] ftxui::Color status_color_for(Phase phase) noexcept {
    switch (phase) {
        case Phase::Complete: return ftxui::Color::GreenLight;
        case Phase::Failed: return ftxui::Color::RedLight;
        case Phase::Cancelled: return ftxui::Color::YellowLight;
        case Phase::Download: return ftxui::Color::GreenLight;
        case Phase::Upload: return ftxui::Color::MagentaLight;
        default: return ftxui::Color::CyanLight;
    }
}

[[nodiscard]] ftxui::GraphFunction make_graph_fn(std::vector<double> series) {
    return [data = std::move(series)](int width, int height) -> std::vector<int> {
        if (width <= 0 || height <= 0) {
            return {};
        }
        const auto w = static_cast<std::size_t>(width);
        if (data.empty()) {
            std::vector<int> zeros(w, 0);
            return zeros;
        }
        const auto binned = resample_sparkline(data, w);
        const auto max_it = std::ranges::max_element(binned);
        const double peak = max_it != binned.end() ? *max_it : 0.0;
        if (peak <= 0.0) {
            std::vector<int> zeros(w, 0);
            return zeros;
        }

        std::vector<int> out;
        out.reserve(w);
        const auto scale = static_cast<double>(height - 1);
        for (double val : binned) {
            const double norm = std::clamp(val / peak, 0.0, 1.0);
            out.push_back(static_cast<int>(std::llround(norm * scale)));
        }
        if (out.size() < w) {
            out.resize(w, out.back());
        }
        return out;
    };
}

[[nodiscard]] ftxui::Element render_stepper(Phase phase, bool use_color) {
    constexpr std::array<std::pair<int, std::string_view>, 5> STEPS = {
        {
            {1, "Meta"},
            {2, "Ping"},
            {3, "Download"},
            {4, "Upload"},
            {5, "Done"},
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
        if (current > rank || current == 5) {
            items.push_back(colored_text(std::format("● {}", label), ftxui::Color::GreenLight, use_color));
        } else if (current == rank) {
            items.push_back(colored_text(std::format("◉ {}", label), ftxui::Color::CyanLight, use_color) | ftxui::bold);
        } else {
            items.push_back(ftxui::text(std::format("○ {}", label)) | ftxui::dim);
        }
    }
    return ftxui::hbox(std::move(items)) | ftxui::center;
}

[[nodiscard]] ftxui::Element render_transfer_card(std::string_view title,
                                                  ftxui::Color accent,
                                                  const std::string& headline,
                                                  const std::string& detail,
                                                  std::vector<double> series,
                                                  bool use_color) {
    using namespace ftxui;

    const auto chart =
        series.empty()
            ? (text("awaiting samples...") | dim | center | size(HEIGHT, EQUAL, 3))
            : (graph(make_graph_fn(std::move(series))) | maybe_color(accent, use_color) | size(HEIGHT, EQUAL, 3));

    return vbox({
               hbox({
                   colored_text(std::string{title}, accent, use_color) | bold,
                   filler(),
                   text(headline) | bold,
               }),
               chart | flex,
               text(detail) | dim | center,
           }) |
           borderRounded | flex;
}

[[nodiscard]] ftxui::Element render_latency_card(const Model& model) {
    using namespace ftxui;

    const bool use_color = model.m_use_color;
    const std::string headline =
        model.m_latency.transform([](const LatencyStats& l) { return std::format("{:.2f} ms", l.m_avg_ms); })
            .value_or(model.m_phase == Phase::Ping ? "probing..." : "—");

    const std::string detail =
        model.m_latency
            .transform([](const LatencyStats& l) {
                return std::format("min {:.1f} | med {:.1f} | p95 {:.1f} | max {:.1f} | jit {:.2f} | loss {:.1f}%",
                                   l.m_min_ms, l.m_median_ms, l.m_p95_ms, l.m_max_ms, l.m_jitter_ms,
                                   l.m_packet_loss_pct);
            })
            .value_or(std::format("{}/{} probes completed", model.m_pings_sent, model.m_pings_total));

    const auto chart = model.m_ping_samples_ms.empty()
                           ? (text("awaiting latency probes...") | dim | center | size(HEIGHT, EQUAL, 2))
                           : (graph(make_graph_fn(model.m_ping_samples_ms)) |
                              maybe_color(Color::YellowLight, use_color) | size(HEIGHT, EQUAL, 2));

    return vbox({
               hbox({
                   colored_text("LATENCY", Color::YellowLight, use_color) | bold,
                   filler(),
                   text(headline) | bold,
               }),
               chart,
               text(detail) | dim | center,
           }) |
           borderRounded;
}

[[nodiscard]] ftxui::Element render_metadata_row(const Model& model) {
    using namespace ftxui;

    const auto kv = [&](std::string_view label, const std::string& value) {
        return hbox({
            text(std::format("{}: ", label)) | dim,
            text(value),
        });
    };

    const std::string ip_text = model.m_metadata.m_ip.empty() ? "discovering..." : model.m_metadata.m_ip;
    const std::string isp_text = model.m_metadata.m_isp.empty() ? "—" : model.m_metadata.m_isp;
    const std::string loc_text = format_location(model.m_metadata);

    return vbox({
        hbox({
            kv("IP", ip_text),
            filler(),
            kv("Location", loc_text),
            filler(),
            kv("Streams", std::format("{}", model.m_config.m_stream_count)),
        }),
        hbox({
            kv("ISP", isp_text),
            filler(),
            kv("Endpoint", model.m_config.m_endpoint),
        }),
    });
}

[[nodiscard]] std::string_view status_icon(const Model& model) {
    if (is_running(model.m_phase)) {
        return SPINNER_FRAMES.at(model.m_frame % SPINNER_FRAMES.size());
    }
    switch (model.m_phase) {
        case Phase::Complete: return "✓";
        case Phase::Failed: return "✗";
        default: return "•";
    }
}

} // namespace

ftxui::Element render_tui(const Model& model) {
    using namespace ftxui;

    const bool use_color = model.m_use_color;
    const Color status_color = status_color_for(model.m_phase);
    const std::string_view spinner = status_icon(model);

    const double prog = overall_progress(model);

    const auto dl_series = model.m_download_samples |
                           std::views::transform([](const TransferSample& s) { return s.m_mbps; }) |
                           std::ranges::to<std::vector>();
    const double dl_shown =
        model.m_phase == Phase::Download
            ? model.m_download_current_mbps
            : model.m_download.transform([](const TransferStats& s) { return s.m_mbps; }).value_or(0.0);
    const std::string dl_headline =
        (model.m_download || model.m_phase == Phase::Download) ? format_speed(dl_shown) : "—";
    const std::string dl_detail = model.m_download
                                      .transform([](const TransferStats& s) {
                                          return std::format("peak {}  |  {} in {:.1f}s", format_speed(s.m_peak_mbps),
                                                             format_bytes(s.m_bytes), s.m_elapsed_s);
                                      })
                                      .value_or("waiting");

    const auto ul_series = model.m_upload_samples |
                           std::views::transform([](const TransferSample& s) { return s.m_mbps; }) |
                           std::ranges::to<std::vector>();
    const double ul_shown =
        model.m_phase == Phase::Upload
            ? model.m_upload_current_mbps
            : model.m_upload.transform([](const TransferStats& s) { return s.m_mbps; }).value_or(0.0);
    const std::string ul_headline = (model.m_upload || model.m_phase == Phase::Upload) ? format_speed(ul_shown) : "—";
    const std::string ul_detail = model.m_upload
                                      .transform([](const TransferStats& s) {
                                          return std::format("peak {}  |  {} in {:.1f}s", format_speed(s.m_peak_mbps),
                                                             format_bytes(s.m_bytes), s.m_elapsed_s);
                                      })
                                      .value_or("waiting");

    Elements body{
        hbox({
            colored_text("speedtest", Color::CyanLight, use_color) | bold,
            text(std::format("  v{}", VERSION)) | dim,
            filler(),
            colored_text(std::format("{} {}", spinner, phase_label(model.m_phase)), status_color, use_color) | bold,
        }),
        separator(),
        render_metadata_row(model),
        separator(),
        render_stepper(model.m_phase, use_color),
        hbox({
            gauge(static_cast<float>(prog)) | maybe_color(status_color, use_color) | flex,
            text(std::format(" {:3.0f}%", prog * 100.0)) | bold,
        }),
        render_latency_card(model),
        hbox({
            render_transfer_card("DOWNLOAD", Color::GreenLight, dl_headline, dl_detail, dl_series, use_color),
            text(" "),
            render_transfer_card("UPLOAD", Color::MagentaLight, ul_headline, ul_detail, ul_series, use_color),
        }),
    };

    if (model.m_error) {
        body.push_back(hbox({
                           colored_text("Error: ", Color::RedLight, use_color) | bold,
                           text(model.m_error->m_message),
                       }) |
                       borderRounded | maybe_color(Color::RedLight, use_color));
    }

    body.push_back(separator());
    body.push_back(hbox({
        text("[r / Enter]") | bold,
        text(" Rerun    "),
        text("[q / Esc]") | bold,
        text(" Quit"),
        filler(),
        text(std::format("run #{}", model.m_run_id)) | dim,
    }));

    return vbox(std::move(body)) | borderRounded | size(WIDTH, LESS_THAN, 96) | center;
}

std::string render_cli_progress(const Model& model) {
    const std::string_view reset = model.m_use_color ? "\x1b[0m" : "";
    const std::string_view accent = model.m_use_color ? "\x1b[36m" : "";
    const std::string_view yellow = model.m_use_color ? "\x1b[33m" : "";
    const std::string_view green = model.m_use_color ? "\x1b[32m" : "";
    const std::string_view magenta = model.m_use_color ? "\x1b[35m" : "";
    const auto spin = SPINNER_FRAMES.at(model.m_frame % SPINNER_FRAMES.size());

    const auto make_bar = [](double ratio, std::size_t width) {
        const double clamped = std::clamp(std::isfinite(ratio) ? ratio : 0.0, 0.0, 1.0);
        const auto filled = static_cast<std::size_t>(std::llround(clamped * static_cast<double>(width)));
        std::string out;
        out.reserve(width * 3);
        for (std::size_t i = 0; i < filled; ++i) {
            out += "█";
        }
        for (std::size_t i = filled; i < width; ++i) {
            out += "░";
        }
        return out;
    };

    switch (model.m_phase) {
        case Phase::Metadata: return std::format("{}{}{} Discovering server...", accent, spin, reset);
        case Phase::Ping: {
            const auto avg =
                model.m_latency.transform([](const LatencyStats& l) { return std::format("{:.2f} ms", l.m_avg_ms); })
                    .value_or("...");
            return std::format("{}{}{} Latency  [{}/{}] avg {}", yellow, spin, reset, model.m_pings_sent,
                               model.m_pings_total, avg);
        }
        case Phase::Download:
            return std::format("{}{}{} Download [{}] {:3.0f}%  {} ({})", green, spin, reset,
                               make_bar(model.m_download_progress, 22), model.m_download_progress * 100.0,
                               format_speed(model.m_download_current_mbps), format_bytes(model.m_download_bytes));
        case Phase::Upload:
            return std::format("{}{}{} Upload   [{}] {:3.0f}%  {} ({})", magenta, spin, reset,
                               make_bar(model.m_upload_progress, 22), model.m_upload_progress * 100.0,
                               format_speed(model.m_upload_current_mbps), format_bytes(model.m_upload_bytes));
        case Phase::Idle:
        case Phase::Complete:
        case Phase::Failed:
        case Phase::Cancelled: return std::string{phase_label(model.m_phase)};
    }
    std::unreachable();
}

} // namespace speedtest
