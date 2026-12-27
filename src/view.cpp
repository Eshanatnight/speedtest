#include "view.hpp"

#include "domain.hpp"
#include "metrics.hpp"

#include <ftxui/dom/canvas.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/dom/linear_gradient.hpp>
#include <ftxui/dom/node.hpp>
#include <ftxui/screen/cell.hpp>
#include <ftxui/screen/color.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <numbers>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace speedtest {

static constexpr std::array<std::string_view, 10> SPINNER_FRAMES = {
    "⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏",
};
static constexpr std::array<std::string_view, 8> HISTOGRAM_BLOCKS = {
    "▁", "▂", "▃", "▄", "▅", "▆", "▇", "█",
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
static constexpr std::size_t CLI_BAR_WIDTH = 22;
static constexpr std::size_t UTF8_BLOCK_BYTES = 3;

static constexpr std::size_t HISTOGRAM_BINS = 10;
static constexpr std::size_t WHISKER_BAR_WIDTH = 24;
static constexpr unsigned char UTF8_CONT_MASK = 0xC0U;
static constexpr unsigned char UTF8_CONT_VALUE = 0x80U;
static constexpr std::string_view SCHEME_HTTPS = "https://";
static constexpr std::string_view SCHEME_HTTP = "http://";

static constexpr double HALF = 0.5;
static constexpr double QUARTER = 0.25;
static constexpr float HALF_F = 0.5F;
static constexpr float DOUBLE_F = 2.0F;
static constexpr float FILL_GRADIENT_SCALE = 0.65F;
static constexpr double Y_HEADROOM_FACTOR = 1.1;
static constexpr std::size_t MIN_AXIS_WIDTH = 3;
static constexpr std::size_t CONN_FIELD_MAX_CHARS = 19;
static constexpr std::size_t HOST_MAX_CHARS = 26;
static constexpr int CONN_CARD_WIDTH = 26;
static constexpr int DIST_CARD_WIDTH = 30;
static constexpr int DIAL_CANVAS_W = 36;
static constexpr int DIAL_CANVAS_H = 16;
static constexpr int DIAL_DISPLAY_H = 4;
static constexpr int CHART_CANVAS_W = 24;
static constexpr int CHART_CANVAS_H = 12;
static constexpr int OVERLAY_CANVAS_W = 32;
static constexpr int LATENCY_DISPLAY_H = 3;
static constexpr int MIN_GRID_DIM = 4;
static constexpr int GRID_DASH_STEP = 4;
static constexpr int AVG_DASH_STEP = 6;
static constexpr int AREA_CREST_DEPTH = 4;
static constexpr int DIAL_MIN_W = 12;
static constexpr int DIAL_MIN_H = 8;
static constexpr int DIAL_ARC_STEPS = 72;
static constexpr double DIAL_MIN_RY = 4.0;
static constexpr double DIAL_MIN_RX = 5.0;
static constexpr double DIAL_CY_MARGIN = 2.0;
static constexpr double DIAL_RY_MARGIN = 1.5;
static constexpr double DIAL_RX_MARGIN = 2.5;
static constexpr double DIAL_ASPECT = 1.48;
static constexpr double DIAL_STROKE_INNER = -1.2;
static constexpr double DIAL_TICK_OFFSET = 1.5;
static constexpr double DIAL_PEAK_INNER = -2.3;
static constexpr double DIAL_PEAK_OUTER = 1.3;
static constexpr double DIAL_NEEDLE_INNER_FACTOR = 0.48;
static constexpr double DIAL_NEEDLE_OUTER_MARGIN = 0.5;
static constexpr int LAT_BAR_WIDE_THRESHOLD = 6;
static constexpr double RTT_FAST_FLOOR_MS = 30.0;
static constexpr double RTT_FAST_AVG_MULT = 1.15;
static constexpr double RTT_MID_FLOOR_MS = 80.0;
static constexpr double RTT_MID_AVG_MULT = 1.45;

static constexpr unsigned int RGB_RED_SHIFT = 16U;
static constexpr unsigned int RGB_GREEN_SHIFT = 8U;
static constexpr unsigned int RGB_BYTE_MASK = 0xFFU;

static constexpr std::uint32_t COLOR_BORDER_IDLE = 0x4B5569U;
static constexpr std::uint32_t COLOR_GRID = 0x374151U;
static constexpr std::uint32_t COLOR_TRACK = 0x3C485CU;
static constexpr std::uint32_t COLOR_MUTED = 0x94A3B8U;
static constexpr std::uint32_t COLOR_AVG_LINE = 0xE2E8F0U;
static constexpr std::uint32_t COLOR_PEAK_DOT = 0xFDE047U;
static constexpr std::uint32_t COLOR_BAD = 0xF87171U;

static constexpr std::uint32_t COLOR_DL_START = 0x10B981U;
static constexpr std::uint32_t COLOR_DL_MID = 0x2DD4BFU;
static constexpr std::uint32_t COLOR_DL_END = 0x38BDF8U;
static constexpr std::uint32_t COLOR_DL_FILL = 0x125C54U;

static constexpr std::uint32_t COLOR_UL_START = 0x818CF8U;
static constexpr std::uint32_t COLOR_UL_MID = 0xC084FCU;
static constexpr std::uint32_t COLOR_UL_END = 0xF472B6U;
static constexpr std::uint32_t COLOR_UL_FILL = 0x5C307AU;

static constexpr std::uint32_t COLOR_PING_FAST = 0x34D399U;
static constexpr std::uint32_t COLOR_PING_MID = 0xFBBF24U;
static constexpr std::uint32_t COLOR_PING_HIGH = 0xFB7185U;
static constexpr std::uint32_t COLOR_PING_LINE = 0xFDD258U;

[[nodiscard]] static auto make_rgb(std::uint32_t hex) -> ftxui::Color {
    return ftxui::Color::RGB(static_cast<std::uint8_t>((hex >> RGB_RED_SHIFT) & RGB_BYTE_MASK),
                             static_cast<std::uint8_t>((hex >> RGB_GREEN_SHIFT) & RGB_BYTE_MASK),
                             static_cast<std::uint8_t>(hex & RGB_BYTE_MASK));
}

template <class T> [[nodiscard]] static auto span_at(std::span<const T> items, std::size_t idx) -> const T& {
    return items.subspan(idx, 1).front();
}

namespace {

struct Theme {
    ftxui::Color m_border_idle = make_rgb(COLOR_BORDER_IDLE);
    ftxui::Color m_grid = make_rgb(COLOR_GRID);
    ftxui::Color m_track = make_rgb(COLOR_TRACK);
    ftxui::Color m_muted = make_rgb(COLOR_MUTED);
    ftxui::Color m_avg_line = make_rgb(COLOR_AVG_LINE);
    ftxui::Color m_peak_dot = make_rgb(COLOR_PEAK_DOT);
    ftxui::Color m_bad = make_rgb(COLOR_BAD);

    ftxui::Color m_dl_start = make_rgb(COLOR_DL_START);
    ftxui::Color m_dl_mid = make_rgb(COLOR_DL_MID);
    ftxui::Color m_dl_end = make_rgb(COLOR_DL_END);
    ftxui::Color m_dl_fill = make_rgb(COLOR_DL_FILL);

    ftxui::Color m_ul_start = make_rgb(COLOR_UL_START);
    ftxui::Color m_ul_mid = make_rgb(COLOR_UL_MID);
    ftxui::Color m_ul_end = make_rgb(COLOR_UL_END);
    ftxui::Color m_ul_fill = make_rgb(COLOR_UL_FILL);

    ftxui::Color m_ping_fast = make_rgb(COLOR_PING_FAST);
    ftxui::Color m_ping_mid = make_rgb(COLOR_PING_MID);
    ftxui::Color m_ping_high = make_rgb(COLOR_PING_HIGH);
    ftxui::Color m_ping_line = make_rgb(COLOR_PING_LINE);
};

struct SeriesPalette {
    ftxui::Color m_start;
    ftxui::Color m_mid;
    ftxui::Color m_end;
    ftxui::Color m_fill;
    ftxui::Color m_border_active;
};

struct DialGeometry {
    double m_cx;
    double m_cy;
    double m_rx;
    double m_ry;
};

struct TransferChartSpec {
    std::string_view m_title;
    std::string_view m_empty_label;
    std::span<const TransferSample> m_samples;
    std::optional<TransferStats> m_stats;
    double m_current_mbps;
    double m_elapsed_s;
    double m_phase_duration_s;
    bool m_is_active;
    std::size_t m_frame;
    SeriesPalette m_palette;
    bool m_use_color;
};

struct LatencyBarSpec {
    std::span<const double> m_rtts;
    double m_y_max;
    double m_avg_ms;
    std::size_t m_slots;
    bool m_use_color;
};

} // namespace

[[nodiscard]] static auto make_theme() -> Theme {
    return Theme{};
}

[[nodiscard]] static auto download_palette(const Theme& theme) -> SeriesPalette {
    return SeriesPalette{
        .m_start = theme.m_dl_start,
        .m_mid = theme.m_dl_mid,
        .m_end = theme.m_dl_end,
        .m_fill = theme.m_dl_fill,
        .m_border_active = theme.m_dl_mid,
    };
}

[[nodiscard]] static auto upload_palette(const Theme& theme) -> SeriesPalette {
    return SeriesPalette{
        .m_start = theme.m_ul_start,
        .m_mid = theme.m_ul_mid,
        .m_end = theme.m_ul_end,
        .m_fill = theme.m_ul_fill,
        .m_border_active = theme.m_ul_mid,
    };
}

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

[[nodiscard]] static auto maybe_gradient(const ftxui::LinearGradient& grad, bool use_color) -> ftxui::Decorator {
    if (!use_color) {
        return [](ftxui::Element elem) -> ftxui::Element { return elem; };
    }
    return ftxui::color(grad);
}

[[nodiscard]] static auto colored_text(std::string_view value, ftxui::Color tint, bool use_color) -> ftxui::Element {
    return ftxui::text(value) | maybe_color(tint, use_color);
}

[[nodiscard]] static auto
interpolate_triple(float factor, const ftxui::Color& start, const ftxui::Color& mid, const ftxui::Color& end)
    -> ftxui::Color {
    const float clamped = std::clamp(factor, 0.0F, 1.0F);
    if (clamped <= HALF_F) {
        return ftxui::Color::Interpolate(clamped * DOUBLE_F, start, mid);
    }
    return ftxui::Color::Interpolate((clamped - HALF_F) * DOUBLE_F, mid, end);
}

[[nodiscard]] static auto status_color_for(Phase phase, const Theme& theme) -> ftxui::Color {
    switch (phase) {
        case Phase::Complete: return theme.m_dl_start;
        case Phase::Failed: return theme.m_bad;
        case Phase::Cancelled:
        case Phase::Ping: return theme.m_ping_mid;
        case Phase::Download: return theme.m_dl_mid;
        case Phase::Upload: return theme.m_ul_mid;
        case Phase::Idle:
        case Phase::Metadata: return theme.m_dl_end;
    }
    std::unreachable();
}

[[nodiscard]] static auto progress_gradient_for(Phase phase, const Theme& theme) -> ftxui::LinearGradient {
    switch (phase) {
        case Phase::Upload:
            return ftxui::LinearGradient().Angle(0.0F).Stop(theme.m_ul_start).Stop(theme.m_ul_mid).Stop(theme.m_ul_end);
        case Phase::Ping: return ftxui::LinearGradient().Angle(0.0F).Stop(theme.m_ping_fast).Stop(theme.m_ping_mid);
        case Phase::Failed: return ftxui::LinearGradient().Angle(0.0F).Stop(theme.m_bad).Stop(theme.m_ping_high);
        case Phase::Cancelled: return ftxui::LinearGradient().Angle(0.0F).Stop(theme.m_ping_mid).Stop(theme.m_muted);
        case Phase::Idle:
        case Phase::Metadata:
        case Phase::Download:
        case Phase::Complete:
            return ftxui::LinearGradient().Angle(0.0F).Stop(theme.m_dl_start).Stop(theme.m_dl_mid).Stop(theme.m_dl_end);
    }
    std::unreachable();
}

[[nodiscard]] static auto grade_color(std::string_view grade, const Theme& theme) -> ftxui::Color {
    if (grade == "A+" || grade == "A") {
        return theme.m_dl_start;
    }
    if (grade == "B") {
        return theme.m_dl_end;
    }
    if (grade == "C") {
        return theme.m_ping_mid;
    }
    return theme.m_bad;
}

[[nodiscard]] static auto is_utf8_continuation(char chr) noexcept -> bool {
    return (static_cast<unsigned char>(chr) & UTF8_CONT_MASK) == UTF8_CONT_VALUE;
}

[[nodiscard]] static auto truncate_utf8(std::string_view input, std::size_t max_chars) -> std::string {
    if (max_chars == 0) {
        return {};
    }
    std::size_t count = 0;
    for (std::size_t pos = 0; pos < input.size(); ++pos) {
        if (!is_utf8_continuation(input.at(pos))) {
            if (count == max_chars) {
                if (max_chars == 1) {
                    return "…";
                }
                std::size_t trim = pos;
                while (trim > 0 && is_utf8_continuation(input.at(trim - 1))) {
                    --trim;
                }
                if (trim > 0) {
                    --trim;
                }
                return std::string{input.substr(0, trim)} + "…";
            }
            ++count;
        }
    }
    return std::string{input};
}

[[nodiscard]] static auto endpoint_host(std::string_view endpoint) -> std::string_view {
    if (endpoint.starts_with(SCHEME_HTTPS)) {
        endpoint.remove_prefix(SCHEME_HTTPS.size());
    } else if (endpoint.starts_with(SCHEME_HTTP)) {
        endpoint.remove_prefix(SCHEME_HTTP.size());
    }
    const auto slash = endpoint.find('/');
    return slash == std::string_view::npos ? endpoint : endpoint.substr(0, slash);
}

[[nodiscard]] static auto
styled_window(ftxui::Element title, ftxui::Element content, ftxui::Color border_color, bool use_color)
    -> ftxui::Element {
    return ftxui::window(std::move(title), std::move(content), ftxui::ROUNDED) | maybe_color(border_color, use_color);
}

static auto draw_pt(ftxui::Canvas& canvas, int pos_x, int pos_y, const ftxui::Color& col, bool use_color) -> void {
    if (pos_x < 0 || pos_x >= canvas.width() || pos_y < 0 || pos_y >= canvas.height()) {
        return;
    }
    if (use_color) {
        canvas.DrawPoint(pos_x, pos_y, true, col);
    } else {
        canvas.DrawPointOn(pos_x, pos_y);
    }
}

static auto draw_line(
    ftxui::Canvas& canvas, int x1_pos, int y1_pos, int x2_pos, int y2_pos, const ftxui::Color& col, bool use_color)
    -> void {
    if (canvas.width() <= 0 || canvas.height() <= 0) {
        return;
    }
    const int cx1 = std::clamp(x1_pos, 0, canvas.width() - 1);
    const int cy1 = std::clamp(y1_pos, 0, canvas.height() - 1);
    const int cx2 = std::clamp(x2_pos, 0, canvas.width() - 1);
    const int cy2 = std::clamp(y2_pos, 0, canvas.height() - 1);
    if (use_color) {
        canvas.DrawPointLine(cx1, cy1, cx2, cy2, col);
    } else {
        canvas.DrawPointLine(cx1, cy1, cx2, cy2);
    }
}

static auto draw_dashed_h(ftxui::Canvas& canvas, int pos_y, const ftxui::Color& col, int step, bool use_color) -> void {
    for (int pos_x = 0; pos_x < canvas.width(); pos_x += step) {
        draw_pt(canvas, pos_x, pos_y, col, use_color);
    }
}

static auto draw_canvas_grid(ftxui::Canvas& canvas, const Theme& theme, bool use_color) -> void {
    const int width = canvas.width();
    const int height = canvas.height();
    if (width < MIN_GRID_DIM || height < MIN_GRID_DIM) {
        return;
    }
    draw_dashed_h(canvas, 0, theme.m_grid, GRID_DASH_STEP, use_color);
    draw_dashed_h(canvas, (height - 1) / 2, theme.m_grid, GRID_DASH_STEP, use_color);
    for (int frac = 1; frac <= 3; ++frac) {
        const int grid_x = (frac * (width - 1)) / GRID_DASH_STEP;
        for (int pos_y = 0; pos_y < height; pos_y += GRID_DASH_STEP) {
            draw_pt(canvas, grid_x, pos_y, theme.m_grid, use_color);
        }
    }
    for (int pos_x = 0; pos_x < width; pos_x += 2) {
        draw_pt(canvas, pos_x, height - 1, theme.m_grid, use_color);
    }
}

[[nodiscard]] static auto map_samples_to_columns(std::span<const TransferSample> samples, int width, double x_max_s)
    -> std::vector<std::optional<double>> {
    std::vector<std::optional<double>> cols(static_cast<std::size_t>(std::max(0, width)), std::nullopt);
    if (samples.empty() || width <= 0 || x_max_s <= 0.0) {
        return cols;
    }

    const double last_t = std::max(0.0, samples.back().m_elapsed_s);
    if (samples.size() == 1 || last_t <= 0.0) {
        const double frac = std::clamp(last_t / x_max_s, 0.0, 1.0);
        const auto idx = static_cast<std::size_t>(std::llround(frac * static_cast<double>(width - 1)));
        const double val = std::isfinite(samples.back().m_mbps) ? std::max(0.0, samples.back().m_mbps) : 0.0;
        cols.at(std::min(idx, cols.size() - 1)) = val;
        return cols;
    }

    const double first_t = std::max(0.0, samples.front().m_elapsed_s);
    const double start_frac = std::clamp(first_t / x_max_s, 0.0, 1.0);
    const double end_frac = std::clamp(last_t / x_max_s, 0.0, 1.0);
    const auto x_start = static_cast<int>(std::llround(start_frac * static_cast<double>(width - 1)));
    const auto x_end = static_cast<int>(std::llround(end_frac * static_cast<double>(width - 1)));

    std::size_t seg = 0;
    for (int col_x = x_start; col_x <= x_end && col_x < width; ++col_x) {
        const double sample_t =
            width <= 1 ? last_t : (static_cast<double>(col_x) / static_cast<double>(width - 1)) * x_max_s;
        while (seg + 1 < samples.size() && span_at(samples, seg + 1).m_elapsed_s < sample_t) {
            ++seg;
        }
        if (seg + 1 >= samples.size()) {
            const double val = samples.back().m_mbps;
            cols.at(static_cast<std::size_t>(col_x)) = std::isfinite(val) ? std::max(0.0, val) : 0.0;
            continue;
        }
        const auto& left = span_at(samples, seg);
        const auto& right = span_at(samples, seg + 1);
        const double delta_t = right.m_elapsed_s - left.m_elapsed_s;
        const double alpha = delta_t > 0.0 ? std::clamp((sample_t - left.m_elapsed_s) / delta_t, 0.0, 1.0) : 1.0;
        const double val_a = std::isfinite(left.m_mbps) ? std::max(0.0, left.m_mbps) : 0.0;
        const double val_b = std::isfinite(right.m_mbps) ? std::max(0.0, right.m_mbps) : 0.0;
        cols.at(static_cast<std::size_t>(col_x)) = std::lerp(val_a, val_b, alpha);
    }
    return cols;
}

[[nodiscard]] static auto value_to_y(double val, double y_max, int height) noexcept -> int {
    if (height <= 1 || y_max <= 0.0 || !std::isfinite(val)) {
        return std::max(0, height - 1);
    }
    const double norm = std::clamp(val / y_max, 0.0, 1.0);
    return static_cast<int>(std::llround((1.0 - norm) * static_cast<double>(height - 1)));
}

static auto draw_stippled_area(ftxui::Canvas& canvas,
                               std::span<const std::optional<double>> cols,
                               double y_max,
                               const SeriesPalette& palette,
                               bool use_color) -> void {
    const int width = canvas.width();
    const int height = canvas.height();
    for (int pos_x = 0; pos_x < width && static_cast<std::size_t>(pos_x) < cols.size(); ++pos_x) {
        const auto& opt = span_at(cols, static_cast<std::size_t>(pos_x));
        if (!opt) {
            continue;
        }
        const int col_y = value_to_y(*opt, y_max, height);
        for (int pos_y = col_y + 1; pos_y < height - 1; ++pos_y) {
            const bool near_crest = (pos_y - col_y) <= AREA_CREST_DEPTH;
            if (((pos_x + pos_y) % 2 == 0) && (near_crest || (pos_y % 2 == 0))) {
                const float ratio =
                    height > 1 ? 1.0F - (static_cast<float>(pos_y) / static_cast<float>(height - 1)) : 0.0F;
                const auto fill_col =
                    ftxui::Color::Interpolate(ratio * FILL_GRADIENT_SCALE, palette.m_fill, palette.m_mid);
                draw_pt(canvas, pos_x, pos_y, fill_col, use_color);
            }
        }
    }
}

static auto draw_active_head(ftxui::Canvas& canvas,
                             int pos_x,
                             int pos_y,
                             const SeriesPalette& palette,
                             const Theme& theme,
                             std::size_t frame,
                             bool use_color) -> void {
    const auto head_col = (frame % 2 == 0) ? theme.m_avg_line : palette.m_end;
    if (frame % 2 == 0) {
        canvas.DrawPointCircleFilled(pos_x, pos_y, 1, [use_color, head_col](ftxui::Cell& cell) -> void {
            if (use_color) {
                cell.foreground_color = head_col;
            }
        });
    } else {
        draw_pt(canvas, pos_x, pos_y, head_col, use_color);
    }
}

static auto draw_transfer_series(ftxui::Canvas& canvas,
                                 std::span<const std::optional<double>> cols,
                                 double y_max,
                                 const SeriesPalette& palette,
                                 const Theme& theme,
                                 bool draw_area,
                                 bool is_active,
                                 std::size_t frame,
                                 bool use_color) -> void {
    const int width = canvas.width();
    const int height = canvas.height();
    if (width <= 0 || height <= 1 || cols.empty()) {
        return;
    }

    // Draw stippled area fill first so the curve line and markers keep the foreground color.
    if (draw_area) {
        draw_stippled_area(canvas, cols, y_max, palette, use_color);
    }

    int peak_x = -1;
    int peak_y = height - 1;
    double peak_val = -1.0;
    int prev_x = -1;
    int prev_y = -1;
    int last_x = -1;
    int last_y = height - 1;

    for (int pos_x = 0; pos_x < width && static_cast<std::size_t>(pos_x) < cols.size(); ++pos_x) {
        const auto& opt = span_at(cols, static_cast<std::size_t>(pos_x));
        if (!opt) {
            continue;
        }
        const int col_y = value_to_y(*opt, y_max, height);
        const float grad_t = width > 1 ? static_cast<float>(pos_x) / static_cast<float>(width - 1) : 0.0F;
        const auto line_col =
            draw_area ? interpolate_triple(grad_t, palette.m_start, palette.m_mid, palette.m_end) : palette.m_mid;

        if (prev_x >= 0) {
            draw_line(canvas, prev_x, prev_y, pos_x, col_y, line_col, use_color);
        } else {
            draw_pt(canvas, pos_x, col_y, line_col, use_color);
        }

        if (*opt > peak_val) {
            peak_val = *opt;
            peak_x = pos_x;
            peak_y = col_y;
        }
        prev_x = pos_x;
        prev_y = col_y;
        last_x = pos_x;
        last_y = col_y;
    }

    if (peak_x >= 0 && peak_val > 0.0) {
        draw_pt(canvas, peak_x, peak_y, theme.m_peak_dot, use_color);
        draw_pt(canvas, peak_x, std::max(0, peak_y - 1), theme.m_peak_dot, use_color);
    }

    if (is_active && last_x >= 0) {
        draw_active_head(canvas, last_x, last_y, palette, theme, frame, use_color);
    }
}

static auto draw_dial_arc(ftxui::Canvas& canvas,
                          const DialGeometry& geom,
                          int max_step,
                          const ftxui::Color* flat_col,
                          const SeriesPalette* gradient_pal,
                          bool use_color) -> void {
    for (int step = 0; step <= max_step; ++step) {
        const double frac = static_cast<double>(step) / static_cast<double>(DIAL_ARC_STEPS);
        const double angle = std::numbers::pi + (frac * std::numbers::pi);
        const double cos_a = std::cos(angle);
        const double sin_a = std::sin(angle);
        const auto col = gradient_pal != nullptr ? interpolate_triple(static_cast<float>(frac), gradient_pal->m_start,
                                                                      gradient_pal->m_mid, gradient_pal->m_end)
                                                 : *flat_col;
        for (const double radial_offset : {0.0, DIAL_STROKE_INNER}) {
            const int pos_x = static_cast<int>(std::llround(geom.m_cx + ((geom.m_rx + radial_offset) * cos_a)));
            const int pos_y = static_cast<int>(std::llround(geom.m_cy + ((geom.m_ry + radial_offset) * sin_a)));
            draw_pt(canvas, pos_x, pos_y, col, use_color);
        }
    }
}

static auto draw_speed_dial(ftxui::Canvas& canvas,
                            double current_mbps,
                            double peak_mbps,
                            double ceiling_mbps,
                            const SeriesPalette& palette,
                            const Theme& theme,
                            bool is_active,
                            std::size_t frame,
                            bool use_color) -> void {
    const int width = canvas.width();
    const int height = canvas.height();
    if (width < DIAL_MIN_W || height < DIAL_MIN_H) {
        return;
    }

    const double center_x = static_cast<double>(width - 1) * HALF;
    const double center_y = static_cast<double>(height) - DIAL_CY_MARGIN;
    const double radius_y = std::max(DIAL_MIN_RY, center_y - DIAL_RY_MARGIN);
    const double radius_x = std::max(DIAL_MIN_RX, std::min(center_x - DIAL_RX_MARGIN, radius_y * DIAL_ASPECT));
    const DialGeometry geom{.m_cx = center_x, .m_cy = center_y, .m_rx = radius_x, .m_ry = radius_y};

    const double ratio = speed_gauge_ratio(current_mbps, ceiling_mbps);
    const double peak_ratio = speed_gauge_ratio(peak_mbps, ceiling_mbps);

    // Background track ring (2 dots thick).
    draw_dial_arc(canvas, geom, DIAL_ARC_STEPS, &theme.m_track, nullptr, use_color);

    // Outer quarter ticks at 25%, 50%, 75%.
    for (int tick = 1; tick <= 3; ++tick) {
        const double frac = static_cast<double>(tick) * QUARTER;
        const double angle = std::numbers::pi + (frac * std::numbers::pi);
        const int pos_x =
            static_cast<int>(std::llround(geom.m_cx + ((geom.m_rx + DIAL_TICK_OFFSET) * std::cos(angle))));
        const int pos_y =
            static_cast<int>(std::llround(geom.m_cy + ((geom.m_ry + DIAL_TICK_OFFSET) * std::sin(angle))));
        draw_pt(canvas, pos_x, pos_y, theme.m_muted, use_color);
    }

    // Active filled gradient arc.
    const int active_steps = static_cast<int>(std::llround(ratio * static_cast<double>(DIAL_ARC_STEPS)));
    draw_dial_arc(canvas, geom, active_steps, nullptr, &palette, use_color);

    // Peak tick marker along the arc.
    if (peak_mbps > 0.0) {
        const double p_angle = std::numbers::pi + (peak_ratio * std::numbers::pi);
        const int px1 = static_cast<int>(std::llround(geom.m_cx + ((geom.m_rx + DIAL_PEAK_INNER) * std::cos(p_angle))));
        const int py1 = static_cast<int>(std::llround(geom.m_cy + ((geom.m_ry + DIAL_PEAK_INNER) * std::sin(p_angle))));
        const int px2 = static_cast<int>(std::llround(geom.m_cx + ((geom.m_rx + DIAL_PEAK_OUTER) * std::cos(p_angle))));
        const int py2 = static_cast<int>(std::llround(geom.m_cy + ((geom.m_ry + DIAL_PEAK_OUTER) * std::sin(p_angle))));
        draw_line(canvas, px1, py1, px2, py2, theme.m_peak_dot, use_color);
    }

    // Digital tachometer needle segment (outer ring only so inner readout stays unobstructed).
    const double n_angle = std::numbers::pi + (ratio * std::numbers::pi);
    const int nx1 =
        static_cast<int>(std::llround(geom.m_cx + ((geom.m_rx * DIAL_NEEDLE_INNER_FACTOR) * std::cos(n_angle))));
    const int ny1 =
        static_cast<int>(std::llround(geom.m_cy + ((geom.m_ry * DIAL_NEEDLE_INNER_FACTOR) * std::sin(n_angle))));
    const int nx2 =
        static_cast<int>(std::llround(geom.m_cx + ((geom.m_rx - DIAL_NEEDLE_OUTER_MARGIN) * std::cos(n_angle))));
    const int ny2 =
        static_cast<int>(std::llround(geom.m_cy + ((geom.m_ry - DIAL_NEEDLE_OUTER_MARGIN) * std::sin(n_angle))));
    const auto needle_col = is_active && (frame % 2 == 0) ? palette.m_end : theme.m_avg_line;
    draw_line(canvas, nx1, ny1, nx2, ny2, needle_col, use_color);
}

[[nodiscard]] static auto render_speed_dial_card(std::string_view title,
                                                 double current_mbps,
                                                 double peak_mbps,
                                                 bool has_value,
                                                 bool is_active,
                                                 std::size_t frame,
                                                 const SeriesPalette& palette,
                                                 const Theme& theme,
                                                 bool use_color) -> ftxui::Element {
    const double ceiling = dial_ceiling_mbps(std::max(current_mbps, peak_mbps));
    const std::string headline = has_value ? format_speed(current_mbps) : "—";
    const std::string peak_tag = peak_mbps > 0.0 ? std::format(" · pk {}", format_axis_speed(peak_mbps)) : "";
    const std::string max_label = format_axis_speed(ceiling);
    std::string_view dot = "○";
    if (is_active && (frame % 2 == 0)) {
        dot = "◉";
    } else if (has_value) {
        dot = "●";
    }

    const auto title_el = ftxui::hbox({
        ftxui::text(" "),
        colored_text(dot, palette.m_mid, use_color),
        ftxui::text(" "),
        colored_text(title, palette.m_mid, use_color) | ftxui::bold,
        colored_text(peak_tag, theme.m_muted, use_color),
        ftxui::text(" "),
    });

    auto dial_canvas = ftxui::canvas(
        DIAL_CANVAS_W, DIAL_CANVAS_H,
        [current_mbps, peak_mbps, ceiling, palette, theme, is_active, frame, use_color](ftxui::Canvas& canvas) -> void {
            draw_speed_dial(canvas, current_mbps, peak_mbps, ceiling, palette, theme, is_active, frame, use_color);
        });

    auto content = ftxui::vbox({
        std::move(dial_canvas) | ftxui::size(ftxui::HEIGHT, ftxui::EQUAL, DIAL_DISPLAY_H) | ftxui::xflex,
        ftxui::hbox({
            colored_text("0", theme.m_muted, use_color) | ftxui::dim,
            ftxui::filler(),
            ftxui::text(headline) | ftxui::bold |
                maybe_color(has_value ? ftxui::Color::White : theme.m_muted, use_color),
            ftxui::filler(),
            colored_text(max_label, theme.m_muted, use_color) | ftxui::dim,
        }),
    });

    const auto border_col = is_active ? palette.m_border_active : theme.m_border_idle;
    return styled_window(title_el, std::move(content), border_col, use_color) | ftxui::xflex;
}

[[nodiscard]] static auto render_connection_card(const Model& model, const Theme& theme) -> ftxui::Element {
    const bool use_color = model.m_use_color;
    const auto kv_row = [use_color, &theme](std::string_view label, const std::string& val,
                                            ftxui::Color val_col) -> ftxui::Element {
        return ftxui::hbox({
            colored_text(label, theme.m_muted, use_color) | ftxui::dim,
            ftxui::text(val) | maybe_color(val_col, use_color),
        });
    };

    const std::string ip_val =
        model.m_metadata.m_ip.empty() ? "discovering..." : truncate_utf8(model.m_metadata.m_ip, CONN_FIELD_MAX_CHARS);
    const std::string isp_val =
        model.m_metadata.m_isp.empty() ? "—" : truncate_utf8(model.m_metadata.m_isp, CONN_FIELD_MAX_CHARS);
    const std::string loc_val = truncate_utf8(format_location(model.m_metadata), CONN_FIELD_MAX_CHARS);
    const std::string cfg_val = std::format("{}x · {}s · {}p", model.m_config.m_stream_count,
                                            model.m_config.m_phase_duration.count(), model.m_config.m_ping_count);

    ftxui::Element bottom_row = ftxui::hbox({
        colored_text("↓ ", theme.m_dl_mid, use_color),
        ftxui::text(format_bytes(model.m_download_bytes)) | maybe_color(ftxui::Color::White, use_color),
        ftxui::text("  "),
        colored_text("↑ ", theme.m_ul_mid, use_color),
        ftxui::text(format_bytes(model.m_upload_bytes)) | maybe_color(ftxui::Color::White, use_color),
    });

    if (const auto rating = compute_quality_rating(model.m_latency, model.m_download, model.m_upload)) {
        const auto gcol = grade_color(rating->m_grade, theme);
        bottom_row = ftxui::hbox({
            colored_text("Grade ", theme.m_muted, use_color) | ftxui::dim,
            colored_text(rating->m_grade, gcol, use_color) | ftxui::bold,
            ftxui::text(" "),
            colored_text(rating->m_label, gcol, use_color),
        });
    }

    const auto title_el = ftxui::hbox({
        ftxui::text(" "),
        colored_text("CONNECTION", theme.m_dl_end, use_color) | ftxui::bold,
        ftxui::text(" "),
    });

    auto content = ftxui::vbox({
        kv_row("IP  ", ip_val, ftxui::Color::White),
        kv_row("ISP ", isp_val, ftxui::Color::White),
        kv_row("Loc ", loc_val, ftxui::Color::White),
        kv_row("Cfg ", cfg_val, theme.m_muted),
        std::move(bottom_row),
    });

    const auto border_col = model.m_phase == Phase::Metadata ? theme.m_dl_end : theme.m_border_idle;
    return styled_window(title_el, std::move(content), border_col, use_color) |
           ftxui::size(ftxui::WIDTH, ftxui::EQUAL, CONN_CARD_WIDTH);
}

[[nodiscard]] static auto
render_y_axis(double y_max, std::string_view zero_label, const Theme& theme, bool use_color, bool is_speed)
    -> ftxui::Element {
    const std::string top = is_speed ? format_axis_speed(y_max) : format_axis_ms(y_max);
    const std::string mid = is_speed ? format_axis_speed(y_max * HALF) : format_axis_ms(y_max * HALF);
    const std::size_t col_w = std::max({top.size(), mid.size(), zero_label.size(), MIN_AXIS_WIDTH});
    const auto pad = [col_w](std::string_view label) -> std::string { return std::format("{:>{}}", label, col_w); };

    return ftxui::vbox({
               colored_text(pad(top), theme.m_muted, use_color) | ftxui::dim,
               ftxui::filler(),
               colored_text(pad(mid), theme.m_muted, use_color) | ftxui::dim,
               ftxui::filler(),
               colored_text(pad(zero_label), theme.m_muted, use_color) | ftxui::dim,
           }) |
           ftxui::yflex;
}

[[nodiscard]] static auto render_x_axis(double x_max_s, const Theme& theme, std::size_t left_pad, bool use_color)
    -> ftxui::Element {
    const std::string lead(left_pad, ' ');
    const std::string mid = std::format("{:.1f}s", x_max_s * HALF);
    const std::string end = std::format("{:.0f}s", x_max_s);
    return ftxui::hbox({
        ftxui::text(lead),
        colored_text("0s", theme.m_muted, use_color) | ftxui::dim,
        ftxui::filler(),
        colored_text(mid, theme.m_muted, use_color) | ftxui::dim,
        ftxui::filler(),
        colored_text(end, theme.m_muted, use_color) | ftxui::dim,
    });
}

[[nodiscard]] static auto max_sample_mbps(std::span<const TransferSample> samples) -> double {
    if (samples.empty()) {
        return 0.0;
    }
    return std::ranges::max(samples | std::views::transform([](const TransferSample& sample) -> double {
                                return std::isfinite(sample.m_mbps) ? std::max(0.0, sample.m_mbps) : 0.0;
                            }));
}

[[nodiscard]] static auto render_transfer_chart_card(const TransferChartSpec& spec, const Theme& theme)
    -> ftxui::Element {
    const double peak = std::max(
        {max_sample_mbps(spec.m_samples), spec.m_current_mbps, spec.m_stats ? spec.m_stats->m_peak_mbps : 0.0});
    const double y_max = nice_axis_max(peak * Y_HEADROOM_FACTOR);
    const double x_max_s = std::max({spec.m_phase_duration_s, spec.m_elapsed_s, 1.0});
    const std::string max_str = format_axis_speed(y_max);
    const std::size_t axis_w = std::max({max_str.size(), format_axis_speed(y_max * HALF).size(), MIN_AXIS_WIDTH});

    const std::string headline = (spec.m_stats || spec.m_is_active)
                                     ? format_speed(spec.m_is_active ? spec.m_current_mbps : spec.m_stats->m_mbps)
                                     : "";
    const std::string meta_tag = spec.m_stats ? std::format(" · {}", format_bytes(spec.m_stats->m_bytes)) : "";

    const auto title_el = ftxui::hbox({
        ftxui::text(" "),
        colored_text(spec.m_title, spec.m_palette.m_mid, spec.m_use_color) | ftxui::bold,
        ftxui::text(headline.empty() ? "" : " "),
        colored_text(headline, ftxui::Color::White, spec.m_use_color) | ftxui::bold,
        colored_text(meta_tag, theme.m_muted, spec.m_use_color),
        ftxui::text(" "),
    });

    std::vector<TransferSample> owned_samples{spec.m_samples.begin(), spec.m_samples.end()};
    const double avg_mbps = spec.m_stats ? spec.m_stats->m_mbps : 0.0;
    const auto palette = spec.m_palette;
    const bool is_active = spec.m_is_active;
    const std::size_t frame = spec.m_frame;
    const bool use_color = spec.m_use_color;

    auto plot =
        ftxui::canvas(CHART_CANVAS_W, CHART_CANVAS_H,
                      [owned_samples = std::move(owned_samples), y_max, x_max_s, avg_mbps, palette, theme, is_active,
                       frame, use_color](ftxui::Canvas& canvas) -> void {
                          draw_canvas_grid(canvas, theme, use_color);
                          if (avg_mbps > 0.0 && canvas.height() > 1) {
                              const int avg_y = value_to_y(avg_mbps, y_max, canvas.height());
                              draw_dashed_h(canvas, avg_y, theme.m_avg_line, AVG_DASH_STEP, use_color);
                          }
                          const auto cols = map_samples_to_columns(owned_samples, canvas.width(), x_max_s);
                          draw_transfer_series(canvas, cols, y_max, palette, theme, true, is_active, frame, use_color);
                      });

    ftxui::Element chart_area =
        spec.m_samples.empty()
            ? ftxui::dbox({
                  std::move(plot) | ftxui::flex,
                  colored_text(spec.m_empty_label, theme.m_muted, use_color) | ftxui::dim | ftxui::center,
              })
            : (std::move(plot) | ftxui::flex);

    auto content = ftxui::vbox({
        ftxui::hbox({
            render_y_axis(y_max, "0", theme, use_color, true),
            ftxui::text(" "),
            std::move(chart_area) | ftxui::flex,
        }) | ftxui::flex,
        render_x_axis(x_max_s, theme, axis_w + 1, use_color),
    });

    const auto border_col = is_active ? palette.m_border_active : theme.m_border_idle;
    return styled_window(title_el, std::move(content), border_col, use_color) | ftxui::flex;
}

[[nodiscard]] static auto render_overlay_chart_card(const Model& model, const Theme& theme) -> ftxui::Element {
    const bool use_color = model.m_use_color;
    const auto dl_pal = download_palette(theme);
    const auto ul_pal = upload_palette(theme);

    const double peak = std::max({
        max_sample_mbps(model.m_download_samples),
        max_sample_mbps(model.m_upload_samples),
        model.m_download_current_mbps,
        model.m_upload_current_mbps,
        model.m_download ? model.m_download->m_peak_mbps : 0.0,
        model.m_upload ? model.m_upload->m_peak_mbps : 0.0,
    });
    const double y_max = nice_axis_max(peak * Y_HEADROOM_FACTOR);
    const double x_max_s = std::max({
        static_cast<double>(model.m_config.m_phase_duration.count()),
        model.m_download_elapsed_s,
        model.m_upload_elapsed_s,
        1.0,
    });
    const std::string max_str = format_axis_speed(y_max);
    const std::size_t axis_w = std::max({max_str.size(), format_axis_speed(y_max * HALF).size(), MIN_AXIS_WIDTH});

    const std::string dl_lbl =
        model.m_phase == Phase::Download
            ? format_speed(model.m_download_current_mbps)
            : model.m_download
                  .transform([](const TransferStats& stats) -> std::string { return format_speed(stats.m_mbps); })
                  .value_or("—");
    const std::string ul_lbl =
        model.m_phase == Phase::Upload
            ? format_speed(model.m_upload_current_mbps)
            : model.m_upload
                  .transform([](const TransferStats& stats) -> std::string { return format_speed(stats.m_mbps); })
                  .value_or("—");

    const auto title_el = ftxui::hbox({
        ftxui::text(" "),
        colored_text("THROUGHPUT", theme.m_dl_end, use_color) | ftxui::bold,
        ftxui::text("  "),
        colored_text("● DOWNLOAD ", dl_pal.m_mid, use_color) | ftxui::bold,
        colored_text(dl_lbl, ftxui::Color::White, use_color),
        ftxui::text("   "),
        colored_text("● UPLOAD ", ul_pal.m_mid, use_color) | ftxui::bold,
        colored_text(ul_lbl, ftxui::Color::White, use_color),
        ftxui::text(" "),
    });

    auto dl_samples = model.m_download_samples;
    auto ul_samples = model.m_upload_samples;
    const bool dl_active = model.m_phase == Phase::Download;
    const bool ul_active = model.m_phase == Phase::Upload;
    const std::size_t frame = model.m_frame;

    auto plot = ftxui::canvas(
        OVERLAY_CANVAS_W, CHART_CANVAS_H,
        [dl_samples = std::move(dl_samples), ul_samples = std::move(ul_samples), y_max, x_max_s, dl_pal, ul_pal, theme,
         dl_active, ul_active, frame, use_color](ftxui::Canvas& canvas) -> void {
            draw_canvas_grid(canvas, theme, use_color);
            const auto ul_cols = map_samples_to_columns(ul_samples, canvas.width(), x_max_s);
            const auto dl_cols = map_samples_to_columns(dl_samples, canvas.width(), x_max_s);
            draw_transfer_series(canvas, ul_cols, y_max, ul_pal, theme, true, ul_active, frame, use_color);
            draw_transfer_series(canvas, dl_cols, y_max, dl_pal, theme, false, dl_active, frame, use_color);
        });

    const bool both_empty = model.m_download_samples.empty() && model.m_upload_samples.empty();
    ftxui::Element chart_area =
        both_empty
            ? ftxui::dbox({
                  std::move(plot) | ftxui::flex,
                  colored_text("awaiting transfer samples...", theme.m_muted, use_color) | ftxui::dim | ftxui::center,
              })
            : (std::move(plot) | ftxui::flex);

    auto content = ftxui::vbox({
        ftxui::hbox({
            render_y_axis(y_max, "0", theme, use_color, true),
            ftxui::text(" "),
            std::move(chart_area) | ftxui::flex,
        }) | ftxui::flex,
        render_x_axis(x_max_s, theme, axis_w + 1, use_color),
    });

    auto border_col = theme.m_border_idle;
    if (dl_active) {
        border_col = dl_pal.m_border_active;
    } else if (ul_active) {
        border_col = ul_pal.m_border_active;
    }
    return styled_window(title_el, std::move(content), border_col, use_color) | ftxui::flex;
}

[[nodiscard]] static auto rtt_bar_color(double rtt_ms, double avg_ms, const Theme& theme) -> ftxui::Color {
    if (rtt_ms <= std::max(RTT_FAST_FLOOR_MS, avg_ms * RTT_FAST_AVG_MULT)) {
        return theme.m_ping_fast;
    }
    if (rtt_ms <= std::max(RTT_MID_FLOOR_MS, avg_ms * RTT_MID_AVG_MULT)) {
        return theme.m_ping_mid;
    }
    return theme.m_ping_high;
}

static auto draw_latency_bars(ftxui::Canvas& canvas, const LatencyBarSpec& spec, const Theme& theme) -> void {
    const int width = canvas.width();
    const int height = canvas.height();
    if (width < MIN_GRID_DIM || height < MIN_GRID_DIM) {
        return;
    }
    draw_canvas_grid(canvas, theme, spec.m_use_color);
    if (spec.m_avg_ms > 0.0) {
        draw_dashed_h(canvas, value_to_y(spec.m_avg_ms, spec.m_y_max, height), theme.m_avg_line, AVG_DASH_STEP,
                      spec.m_use_color);
    }
    if (spec.m_rtts.empty()) {
        return;
    }

    std::vector<std::pair<int, int>> tops;
    tops.reserve(spec.m_rtts.size());
    const int bar_half = (width / static_cast<int>(spec.m_slots)) >= LAT_BAR_WIDE_THRESHOLD ? 1 : 0;

    for (std::size_t idx = 0; idx < spec.m_rtts.size(); ++idx) {
        const double rtt = span_at(spec.m_rtts, idx);
        const double x_frac = (static_cast<double>(idx) + HALF) / static_cast<double>(spec.m_slots);
        const int col_x =
            std::clamp(static_cast<int>(std::llround(x_frac * static_cast<double>(width - 1))), 0, width - 1);
        const int col_y = value_to_y(rtt, spec.m_y_max, height);
        const auto bar_col = rtt_bar_color(rtt, spec.m_avg_ms, theme);
        for (int delta_x = -bar_half; delta_x <= bar_half; ++delta_x) {
            const int bar_x = std::clamp(col_x + delta_x, 0, width - 1);
            draw_line(canvas, bar_x, height - 1, bar_x, col_y, bar_col, spec.m_use_color);
        }
        tops.emplace_back(col_x, col_y);
    }

    for (std::size_t idx = 1; idx < tops.size(); ++idx) {
        const auto& prev = tops.at(idx - 1);
        const auto& curr = tops.at(idx);
        draw_line(canvas, prev.first, prev.second, curr.first, curr.second, theme.m_ping_line, spec.m_use_color);
    }
}

[[nodiscard]] static auto render_latency_graph_card(const Model& model, const Theme& theme) -> ftxui::Element {
    const bool use_color = model.m_use_color;
    const double peak = model.m_latency ? model.m_latency->m_max_ms : 0.0;
    const double y_max = nice_axis_max(peak * Y_HEADROOM_FACTOR);
    const double avg_ms = model.m_latency ? model.m_latency->m_avg_ms : 0.0;
    std::string headline;
    if (model.m_latency) {
        headline = std::format(" {:.2f} ms", model.m_latency->m_avg_ms);
    } else if (model.m_phase == Phase::Ping) {
        headline = " probing...";
    }

    const auto title_el = ftxui::hbox({
        ftxui::text(" "),
        colored_text("LATENCY", theme.m_ping_mid, use_color) | ftxui::bold,
        colored_text(headline, ftxui::Color::White, use_color) | ftxui::bold,
        ftxui::text(" "),
    });

    auto rtts = model.m_ping_samples_ms;
    const std::size_t slots = std::max({model.m_pings_total, rtts.size(), std::size_t{1}});

    auto plot =
        ftxui::canvas(CHART_CANVAS_W, CHART_CANVAS_H,
                      [rtts = std::move(rtts), y_max, avg_ms, theme, slots, use_color](ftxui::Canvas& canvas) -> void {
                          draw_latency_bars(canvas,
                                            LatencyBarSpec{
                                                .m_rtts = rtts,
                                                .m_y_max = y_max,
                                                .m_avg_ms = avg_ms,
                                                .m_slots = slots,
                                                .m_use_color = use_color,
                                            },
                                            theme);
                      });

    ftxui::Element chart_area =
        model.m_ping_samples_ms.empty()
            ? ftxui::dbox({
                  std::move(plot) | ftxui::flex,
                  colored_text("awaiting latency probes...", theme.m_muted, use_color) | ftxui::dim | ftxui::center,
              })
            : (std::move(plot) | ftxui::flex);

    const std::string foot_text = model.m_ping_samples_ms.empty()
                                      ? std::format("probes {}/{}", model.m_pings_sent, model.m_pings_total)
                                      : std::format("probes {}/{} · last {:.1f} ms · avg {:.1f} ms", model.m_pings_sent,
                                                    model.m_pings_total, model.m_ping_samples_ms.back(), avg_ms);

    auto content = ftxui::vbox({
        ftxui::hbox({
            render_y_axis(y_max, "0", theme, use_color, false),
            ftxui::text(" "),
            std::move(chart_area) | ftxui::flex,
        }) | ftxui::size(ftxui::HEIGHT, ftxui::EQUAL, LATENCY_DISPLAY_H),
        colored_text(foot_text, theme.m_muted, use_color) | ftxui::dim | ftxui::center,
    });

    const auto border_col = model.m_phase == Phase::Ping ? theme.m_ping_mid : theme.m_border_idle;
    return styled_window(title_el, std::move(content), border_col, use_color) | ftxui::xflex;
}

[[nodiscard]] static auto render_whisker_bar(const LatencyStats& lat, const Theme& theme, bool use_color)
    -> ftxui::Element {
    const double span = lat.m_max_ms - lat.m_min_ms;
    const auto map_pos = [&](double val) -> std::size_t {
        if (span <= 0.0) {
            return WHISKER_BAR_WIDTH / 2;
        }
        const double norm = std::clamp((val - lat.m_min_ms) / span, 0.0, 1.0);
        const double scaled = norm * static_cast<double>(WHISKER_BAR_WIDTH - 1);
        return std::min(WHISKER_BAR_WIDTH - 1, static_cast<std::size_t>(std::llround(scaled)));
    };

    const std::size_t med_idx = map_pos(lat.m_median_ms);
    const std::size_t avg_idx = map_pos(lat.m_avg_ms);
    const std::size_t p95_idx = map_pos(lat.m_p95_ms);

    ftxui::Elements cells;
    cells.reserve(WHISKER_BAR_WIDTH + 2);
    cells.push_back(colored_text("├", theme.m_muted, use_color) | ftxui::dim);
    for (std::size_t idx = 0; idx < WHISKER_BAR_WIDTH; ++idx) {
        if (idx == avg_idx) {
            cells.push_back(colored_text("◆", ftxui::Color::White, use_color) | ftxui::bold);
        } else if (idx == med_idx) {
            cells.push_back(colored_text("┃", theme.m_ping_fast, use_color) | ftxui::bold);
        } else if (idx == p95_idx) {
            cells.push_back(colored_text("│", theme.m_ping_high, use_color) | ftxui::bold);
        } else if (idx < med_idx) {
            cells.push_back(colored_text("═", theme.m_ping_fast, use_color));
        } else if (idx < p95_idx) {
            cells.push_back(colored_text("═", theme.m_ping_mid, use_color));
        } else {
            cells.push_back(colored_text("─", theme.m_ping_high, use_color) | ftxui::dim);
        }
    }
    cells.push_back(colored_text("┤", theme.m_muted, use_color) | ftxui::dim);
    return ftxui::hbox(std::move(cells)) | ftxui::center;
}

[[nodiscard]] static auto render_distribution_card(const Model& model, const Theme& theme) -> ftxui::Element {
    const bool use_color = model.m_use_color;
    const auto title_el = ftxui::hbox({
        ftxui::text(" "),
        colored_text("DISTRIBUTION", theme.m_ping_mid, use_color) | ftxui::bold,
        ftxui::text(" "),
    });

    if (!model.m_latency) {
        auto empty_content = ftxui::vbox({
            ftxui::filler(),
            colored_text("no latency stats yet", theme.m_muted, use_color) | ftxui::dim | ftxui::center,
            ftxui::filler(),
        });
        return styled_window(title_el, std::move(empty_content), theme.m_border_idle, use_color) |
               ftxui::size(ftxui::WIDTH, ftxui::EQUAL, DIST_CARD_WIDTH);
    }

    const auto& lat = *model.m_latency;
    const auto bins = compute_histogram(model.m_ping_samples_ms, HISTOGRAM_BINS, lat.m_min_ms, lat.m_max_ms);
    const std::size_t max_count = bins.empty() ? 0 : std::ranges::max(bins);

    ftxui::Elements hist_cells;
    hist_cells.reserve(bins.size() + 3);
    hist_cells.push_back(colored_text("hist ", theme.m_muted, use_color) | ftxui::dim);
    for (std::size_t idx = 0; idx < bins.size(); ++idx) {
        const std::size_t count = bins.at(idx);
        const double frac = max_count == 0 ? 0.0 : static_cast<double>(count) / static_cast<double>(max_count);
        const auto block_idx =
            std::min(HISTOGRAM_BLOCKS.size() - 1,
                     static_cast<std::size_t>(std::llround(frac * static_cast<double>(HISTOGRAM_BLOCKS.size() - 1))));
        const std::string_view glyph = count == 0 ? "·" : HISTOGRAM_BLOCKS.at(block_idx);
        const float heat = bins.size() > 1 ? static_cast<float>(idx) / static_cast<float>(bins.size() - 1) : 0.0F;
        const auto bar_col = count == 0
                                 ? theme.m_grid
                                 : interpolate_triple(heat, theme.m_ping_fast, theme.m_ping_mid, theme.m_ping_high);
        hist_cells.push_back(colored_text(glyph, bar_col, use_color));
    }
    hist_cells.push_back(colored_text(std::format("  {}/{} ok", lat.m_received, lat.m_sent), theme.m_muted, use_color));

    const auto loss_col = lat.m_packet_loss_pct > 0.0 ? theme.m_bad : theme.m_ping_fast;

    auto content = ftxui::vbox({
        ftxui::hbox({
            colored_text(std::format("min {:.1f}", lat.m_min_ms), theme.m_ping_fast, use_color),
            ftxui::filler(),
            colored_text(std::format("med {:.1f}", lat.m_median_ms), theme.m_muted, use_color),
            ftxui::filler(),
            colored_text(std::format("max {:.1f}", lat.m_max_ms), theme.m_ping_high, use_color),
        }),
        render_whisker_bar(lat, theme, use_color),
        ftxui::hbox(std::move(hist_cells)) | ftxui::center,
        ftxui::hbox({
            colored_text(std::format("jit {:.1f}", lat.m_jitter_ms), theme.m_muted, use_color),
            ftxui::filler(),
            colored_text(std::format("p95 {:.1f}", lat.m_p95_ms), theme.m_muted, use_color),
            ftxui::filler(),
            colored_text(std::format("loss {:.1f}%", lat.m_packet_loss_pct), loss_col, use_color),
        }),
    });

    return styled_window(title_el, std::move(content), theme.m_border_idle, use_color) |
           ftxui::size(ftxui::WIDTH, ftxui::EQUAL, DIST_CARD_WIDTH);
}

[[nodiscard]] static auto render_stepper_and_progress(const Model& model, const Theme& theme) -> ftxui::Element {
    constexpr std::array<std::pair<int, std::string_view>, 5> STEPS = {
        {
            {1, "Meta"},
            {2, "Ping"},
            {3, "Down"},
            {4, "Up"},
            {RANK_DONE, "Done"},
        },
    };

    const bool use_color = model.m_use_color;
    const int current = phase_rank(model.m_phase);
    const auto step_completed = [&](int rank) noexcept -> bool {
        if (current > rank || current == RANK_DONE) {
            return true;
        }
        if (current < 0) {
            switch (rank) {
                case 1: return !model.m_metadata.m_ip.empty();
                case 2: return model.m_pings_sent > 0;
                case 3: return !model.m_download_samples.empty() || model.m_download.has_value();
                case 4: return !model.m_upload_samples.empty() || model.m_upload.has_value();
                default: return false;
            }
        }
        return false;
    };

    ftxui::Elements step_items;
    bool first = true;
    for (const auto [rank, label] : STEPS) {
        if (!first) {
            step_items.push_back(colored_text(" › ", theme.m_grid, use_color));
        }
        first = false;
        if (step_completed(rank)) {
            step_items.push_back(colored_text(std::format("● {}", label), theme.m_dl_start, use_color));
        } else if (current == rank) {
            step_items.push_back(
                colored_text(std::format("◉ {}", label), status_color_for(model.m_phase, theme), use_color) |
                ftxui::bold);
        } else {
            step_items.push_back(colored_text(std::format("○ {}", label), theme.m_muted, use_color) | ftxui::dim);
        }
    }

    const double prog = overall_progress(model);
    return ftxui::hbox({
        ftxui::hbox(std::move(step_items)),
        ftxui::text("   "),
        ftxui::gauge(static_cast<float>(prog)) |
            maybe_gradient(progress_gradient_for(model.m_phase, theme), use_color) | ftxui::flex,
        ftxui::text(std::format(" {:3.0f}%", prog * PERCENT_SCALE)) | ftxui::bold,
    });
}

[[nodiscard]] static auto status_icon(const Model& model) -> std::string_view {
    if (is_running(model.m_phase)) {
        return SPINNER_FRAMES.at(model.m_frame % SPINNER_FRAMES.size());
    }
    switch (model.m_phase) {
        case Phase::Complete: return "✓";
        case Phase::Failed: return "✗";
        case Phase::Idle:
        case Phase::Metadata:
        case Phase::Ping:
        case Phase::Download:
        case Phase::Upload:
        case Phase::Cancelled: return "•";
    }
    std::unreachable();
}

auto render_tui(const Model& model) -> ftxui::Element {
    const Theme theme = make_theme();
    const bool use_color = model.m_use_color;
    const ftxui::Color status_color = status_color_for(model.m_phase, theme);
    const std::string_view spinner = status_icon(model);

    const auto brand_grad = ftxui::LinearGradient().Angle(0.0F).Stop(theme.m_dl_start).Stop(theme.m_dl_end);
    const double dl_shown =
        model.m_phase == Phase::Download
            ? model.m_download_current_mbps
            : model.m_download.transform([](const TransferStats& stats) -> double { return stats.m_mbps; })
                  .value_or(0.0);
    const double dl_peak =
        std::max(model.m_download ? model.m_download->m_peak_mbps : 0.0, model.m_download_current_mbps);
    const bool dl_has =
        model.m_download.has_value() || model.m_phase == Phase::Download || !model.m_download_samples.empty();

    const double ul_shown =
        model.m_phase == Phase::Upload
            ? model.m_upload_current_mbps
            : model.m_upload.transform([](const TransferStats& stats) -> double { return stats.m_mbps; }).value_or(0.0);
    const double ul_peak = std::max(model.m_upload ? model.m_upload->m_peak_mbps : 0.0, model.m_upload_current_mbps);
    const bool ul_has = model.m_upload.has_value() || model.m_phase == Phase::Upload || !model.m_upload_samples.empty();

    const double phase_s = static_cast<double>(std::max<std::int64_t>(1, model.m_config.m_phase_duration.count()));

    ftxui::Element graphs = model.m_graph_mode == GraphMode::Overlay
                                ? render_overlay_chart_card(model, theme)
                                : (ftxui::hbox({
                                       render_transfer_chart_card(
                                           TransferChartSpec{
                                               .m_title = "DOWNLOAD",
                                               .m_empty_label = "awaiting download samples...",
                                               .m_samples = model.m_download_samples,
                                               .m_stats = model.m_download,
                                               .m_current_mbps = model.m_download_current_mbps,
                                               .m_elapsed_s = model.m_download_elapsed_s,
                                               .m_phase_duration_s = phase_s,
                                               .m_is_active = model.m_phase == Phase::Download,
                                               .m_frame = model.m_frame,
                                               .m_palette = download_palette(theme),
                                               .m_use_color = use_color,
                                           },
                                           theme),
                                       render_transfer_chart_card(
                                           TransferChartSpec{
                                               .m_title = "UPLOAD",
                                               .m_empty_label = "awaiting upload samples...",
                                               .m_samples = model.m_upload_samples,
                                               .m_stats = model.m_upload,
                                               .m_current_mbps = model.m_upload_current_mbps,
                                               .m_elapsed_s = model.m_upload_elapsed_s,
                                               .m_phase_duration_s = phase_s,
                                               .m_is_active = model.m_phase == Phase::Upload,
                                               .m_frame = model.m_frame,
                                               .m_palette = upload_palette(theme),
                                               .m_use_color = use_color,
                                           },
                                           theme),
                                   }) |
                                   ftxui::flex);

    const std::string_view mode_label = model.m_graph_mode == GraphMode::Split ? "Split" : "Overlay";
    const std::string host = truncate_utf8(endpoint_host(model.m_config.m_endpoint), HOST_MAX_CHARS);

    ftxui::Elements body{
        ftxui::hbox({
            ftxui::text("speedtest") | ftxui::bold | maybe_gradient(brand_grad, use_color),
            colored_text(std::format(" v{}", VERSION), theme.m_muted, use_color) | ftxui::dim,
            ftxui::filler(),
            colored_text(std::format("{} {}", spinner, phase_label(model.m_phase)), status_color, use_color) |
                ftxui::bold,
        }),
        render_stepper_and_progress(model, theme),
        ftxui::hbox({
            render_speed_dial_card("DOWNLOAD", dl_shown, dl_peak, dl_has, model.m_phase == Phase::Download,
                                   model.m_frame, download_palette(theme), theme, use_color),
            render_connection_card(model, theme),
            render_speed_dial_card("UPLOAD", ul_shown, ul_peak, ul_has, model.m_phase == Phase::Upload, model.m_frame,
                                   upload_palette(theme), theme, use_color),
        }),
        std::move(graphs) | ftxui::flex,
        ftxui::hbox({
            render_latency_graph_card(model, theme),
            render_distribution_card(model, theme),
        }),
    };

    if (model.m_error) {
        body.push_back(ftxui::hbox({
            colored_text("⚠ Error: ", theme.m_bad, use_color) | ftxui::bold,
            colored_text(model.m_error->m_message, theme.m_bad, use_color),
        }));
    }

    body.push_back(ftxui::hbox({
        ftxui::text("[r]") | ftxui::bold,
        colored_text(" Rerun  ", theme.m_muted, use_color),
        ftxui::text("[g]") | ftxui::bold,
        colored_text(std::format(" View: {}  ", mode_label), theme.m_muted, use_color),
        ftxui::text("[q]") | ftxui::bold,
        colored_text(" Quit", theme.m_muted, use_color),
        ftxui::filler(),
        colored_text(std::format("run #{} · {}", model.m_run_id, host), theme.m_muted, use_color) | ftxui::dim,
    }));

    return ftxui::vbox(std::move(body)) | ftxui::flex;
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
