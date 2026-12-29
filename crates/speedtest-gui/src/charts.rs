//! GPU-accelerated vector gauges and live charts rendered with GPUI `canvas` and `PathBuilder`.

use std::cell::Cell;
use std::f32::consts::PI;
use std::rc::Rc;

use gpui_kit::{
    Bounds, IntoElement, PathBuilder, Pixels, Point, Styled as _, Window, canvas,
    linear_color_stop, linear_gradient, point, px, quad, size,
};
use speedtest_core::{TransferSample, speed_gauge_ratio};

use crate::theme::{Palette, SeriesPalette, interpolate_triple};

const DIAL_ARC_SEGMENTS: usize = 64;
const DIAL_STROKE_WIDTH: f32 = 10.0;
const DIAL_NEEDLE_WIDTH: f32 = 2.5;
const CHART_LINE_WIDTH: f32 = 2.2;
const AVG_LINE_WIDTH: f32 = 1.25;
const GRID_LINE_WIDTH: f32 = 1.0;
const LAT_TREND_WIDTH: f32 = 1.75;
const DOT_RADIUS_PEAK: f32 = 3.5;
const DOT_RADIUS_HEAD: f32 = 4.5;
const DOT_RADIUS_PULSE: f32 = 9.0;

/// Renders a semicircular speedometer dial with gradient arc, peak tick, and tachometer needle.
pub fn speed_dial_canvas(
    current_mbps: f64,
    peak_mbps: f64,
    ceiling_mbps: f64,
    palette: SeriesPalette,
    theme: Palette,
    is_active: bool,
    pulse_phase: f32,
) -> impl IntoElement {
    let ratio = speed_gauge_ratio(current_mbps, ceiling_mbps) as f32;
    let peak_ratio = speed_gauge_ratio(peak_mbps, ceiling_mbps) as f32;

    canvas(
        move |_, _, _| {},
        move |bounds: Bounds<Pixels>, _, window: &mut Window, _| {
            let w = f32::from(bounds.size.width);
            let h = f32::from(bounds.size.height);
            if w < 40.0 || h < 28.0 {
                return;
            }
            let cx = f32::from(bounds.origin.x) + w * 0.5;
            let cy = f32::from(bounds.origin.y) + h - 10.0;
            let radius = (h - 22.0).min(w * 0.5 - 18.0).max(18.0);

            // Background track arc.
            paint_arc_segment(
                window,
                cx,
                cy,
                radius,
                0.0,
                1.0,
                DIAL_ARC_SEGMENTS,
                DIAL_STROKE_WIDTH,
                theme.track,
            );

            // Subtle quarter ticks outside the ring.
            for q in 1..=3 {
                let frac = q as f32 * 0.25;
                let angle = PI + frac * PI;
                let p1 = polar(cx, cy, radius + 7.5, angle);
                let p2 = polar(cx, cy, radius + 11.5, angle);
                paint_line(window, p1, p2, 1.4, theme.text_dim.alpha(0.6));
            }

            // Active gradient arc rendered in small segments for smooth color progression.
            let active_segs = (ratio * DIAL_ARC_SEGMENTS as f32).round() as usize;
            if active_segs > 0 {
                let step = ratio / active_segs as f32;
                for idx in 0..active_segs {
                    let f0 = idx as f32 * step;
                    let f1 = (f0 + step * 1.15).min(ratio);
                    let col = interpolate_triple(
                        (f0 + f1) * 0.5,
                        palette.start,
                        palette.mid,
                        palette.end,
                    );
                    paint_arc_segment(window, cx, cy, radius, f0, f1, 2, DIAL_STROKE_WIDTH, col);
                }
            }

            // Peak marker tick across the ring.
            if peak_mbps > 0.0 {
                let p_angle = PI + peak_ratio * PI;
                let p1 = polar(cx, cy, radius - DIAL_STROKE_WIDTH * 0.72, p_angle);
                let p2 = polar(cx, cy, radius + DIAL_STROKE_WIDTH * 0.72, p_angle);
                paint_line(window, p1, p2, 2.2, theme.peak_dot);
            }

            // Outer tachometer needle segment (leaves center readout unobstructed).
            let n_angle = PI + ratio * PI;
            let n_inner = polar(cx, cy, radius * 0.56, n_angle);
            let n_outer = polar(cx, cy, radius - DIAL_STROKE_WIDTH * 0.3, n_angle);
            let needle_col = if is_active {
                interpolate_triple(pulse_phase, theme.avg_line, palette.end, theme.avg_line)
            } else {
                theme.avg_line
            };
            paint_line(window, n_inner, n_outer, DIAL_NEEDLE_WIDTH, needle_col);
        },
    )
    .size_full()
}

/// Parameters for rendering a single throughput area chart.
pub struct TransferChartSpec {
    pub samples: Vec<TransferSample>,
    pub y_max: f64,
    pub x_max_s: f64,
    pub avg_mbps: f64,
    pub palette: SeriesPalette,
    pub theme: Palette,
    pub is_active: bool,
    pub pulse_phase: f32,
    pub hover_frac: Option<f32>,
    pub bounds_slot: Option<Rc<Cell<Bounds<Pixels>>>>,
}

/// Renders a single download or upload area chart with dashed gridlines, average line, and live head dot.
pub fn transfer_chart_canvas(spec: TransferChartSpec) -> impl IntoElement {
    canvas(
        move |bounds, _, _| {
            if let Some(slot) = &spec.bounds_slot {
                slot.set(bounds);
            }
        },
        move |bounds: Bounds<Pixels>, _, window: &mut Window, _| {
            paint_chart_grid(window, bounds, spec.theme);

            let h = f32::from(bounds.size.height);
            let ox = f32::from(bounds.origin.x);
            let oy = f32::from(bounds.origin.y);
            let w = f32::from(bounds.size.width);
            if w < 12.0 || h < 12.0 {
                return;
            }

            if spec.avg_mbps > 0.0 && spec.y_max > 0.0 {
                let y = value_to_y(spec.avg_mbps, spec.y_max, oy, h);
                let style = DashStyle {
                    dash: 7.0,
                    gap: 5.0,
                    width: AVG_LINE_WIDTH,
                    color: spec.theme.avg_line.alpha(0.55),
                };
                paint_dashed_h(window, ox, ox + w, y, style);
            }

            paint_transfer_series(
                window,
                bounds,
                &spec.samples,
                spec.y_max,
                spec.x_max_s,
                spec.palette,
                spec.theme,
                true,
                spec.is_active,
                spec.pulse_phase,
            );

            if let Some(frac) = spec.hover_frac {
                let x = ox + frac.clamp(0.0, 1.0) * w;
                paint_dashed_v(
                    window,
                    x,
                    oy,
                    oy + h,
                    DashStyle {
                        dash: 3.0,
                        gap: 3.0,
                        width: 1.0,
                        color: spec.theme.avg_line.alpha(0.8),
                    },
                );
            }
        },
    )
    .size_full()
}

/// Renders both download and upload series on a shared coordinate space.
#[allow(clippy::too_many_arguments)]
pub fn overlay_chart_canvas(
    dl_samples: Vec<TransferSample>,
    ul_samples: Vec<TransferSample>,
    y_max: f64,
    x_max_s: f64,
    theme: Palette,
    dl_active: bool,
    ul_active: bool,
    pulse_phase: f32,
) -> impl IntoElement {
    canvas(
        move |_, _, _| {},
        move |bounds: Bounds<Pixels>, _, window: &mut Window, _| {
            paint_chart_grid(window, bounds, theme);
            paint_transfer_series(
                window,
                bounds,
                &ul_samples,
                y_max,
                x_max_s,
                theme.upload,
                theme,
                true,
                ul_active,
                pulse_phase,
            );
            paint_transfer_series(
                window,
                bounds,
                &dl_samples,
                y_max,
                x_max_s,
                theme.download,
                theme,
                false,
                dl_active,
                pulse_phase,
            );
        },
    )
    .size_full()
}

/// Renders latency probe bars colored by RTT threshold, average dashed line, and trend polyline.
pub fn latency_chart_canvas(
    rtts_ms: Vec<f64>,
    y_max: f64,
    avg_ms: f64,
    slots: usize,
    theme: Palette,
) -> impl IntoElement {
    canvas(
        move |_, _, _| {},
        move |bounds: Bounds<Pixels>, _, window: &mut Window, _| {
            paint_chart_grid(window, bounds, theme);

            let ox = f32::from(bounds.origin.x);
            let oy = f32::from(bounds.origin.y);
            let w = f32::from(bounds.size.width);
            let h = f32::from(bounds.size.height);
            if w < 16.0 || h < 16.0 {
                return;
            }

            if avg_ms > 0.0 && y_max > 0.0 {
                let avg_y = value_to_y(avg_ms, y_max, oy, h);
                let style = DashStyle {
                    dash: 7.0,
                    gap: 5.0,
                    width: AVG_LINE_WIDTH,
                    color: theme.avg_line.alpha(0.5),
                };
                paint_dashed_h(window, ox, ox + w, avg_y, style);
            }

            if rtts_ms.is_empty() || y_max <= 0.0 {
                return;
            }

            let effective_slots = slots.max(rtts_ms.len()).max(1) as f32;
            let slot_w = w / effective_slots;
            let bar_w = (slot_w * 0.56).clamp(3.0, 18.0);
            let mut tops = Vec::with_capacity(rtts_ms.len());

            for (idx, &rtt) in rtts_ms.iter().enumerate() {
                let cx = ox + (idx as f32 + 0.5) * slot_w;
                let top_y = value_to_y(rtt, y_max, oy, h);
                let bottom_y = oy + h;
                let bar_h = (bottom_y - top_y).max(2.0);
                let color = theme.rtt_color(rtt, avg_ms);

                let bar_bounds = Bounds::new(
                    point(px(cx - bar_w * 0.5), px(bottom_y - bar_h)),
                    size(px(bar_w), px(bar_h)),
                );
                window.paint_quad(quad(
                    bar_bounds,
                    px(3.0),
                    linear_gradient(
                        180.0,
                        linear_color_stop(color.alpha(0.95), 0.0),
                        linear_color_stop(color.alpha(0.32), 1.0),
                    ),
                    px(0.0),
                    gpui_kit::transparent_black(),
                    Default::default(),
                ));
                tops.push(point(px(cx), px(top_y)));
            }

            if tops.len() >= 2 {
                let mut builder = PathBuilder::stroke(px(LAT_TREND_WIDTH));
                for (idx, pt) in tops.iter().enumerate() {
                    if idx == 0 {
                        builder.move_to(*pt);
                    } else {
                        builder.line_to(*pt);
                    }
                }
                if let Ok(path) = builder.build() {
                    window.paint_path(path, theme.ping_line.alpha(0.85));
                }
            }
        },
    )
    .size_full()
}

/// Renders a horizontal box-whisker summary bar showing min, median, avg, p95, and max RTT.
pub fn whisker_bar_canvas(
    min_ms: f64,
    med_ms: f64,
    avg_ms: f64,
    p95_ms: f64,
    max_ms: f64,
    theme: Palette,
) -> impl IntoElement {
    canvas(
        move |_, _, _| {},
        move |bounds: Bounds<Pixels>, _, window: &mut Window, _| {
            let ox = f32::from(bounds.origin.x) + 4.0;
            let oy = f32::from(bounds.origin.y);
            let w = (f32::from(bounds.size.width) - 8.0).max(1.0);
            let cy = oy + f32::from(bounds.size.height) * 0.5;
            let span = max_ms - min_ms;
            let map_x = |val: f64| -> f32 {
                if span <= 0.0 {
                    ox + w * 0.5
                } else {
                    ox + ((val - min_ms) / span).clamp(0.0, 1.0) as f32 * w
                }
            };

            let x_med = map_x(med_ms);
            let x_avg = map_x(avg_ms);
            let x_p95 = map_x(p95_ms);

            // Base line.
            paint_line(
                window,
                point(px(ox), px(cy)),
                point(px(ox + w), px(cy)),
                2.0,
                theme.border,
            );
            // IQR/fast-to-median segment.
            paint_line(
                window,
                point(px(ox), px(cy)),
                point(px(x_med), px(cy)),
                4.0,
                theme.ping_fast,
            );
            // Median-to-p95 segment.
            paint_line(
                window,
                point(px(x_med), px(cy)),
                point(px(x_p95), px(cy)),
                4.0,
                theme.ping_mid,
            );
            // p95-to-max tail.
            paint_line(
                window,
                point(px(x_p95), px(cy)),
                point(px(ox + w), px(cy)),
                2.5,
                theme.ping_high.alpha(0.75),
            );

            // End caps.
            paint_line(
                window,
                point(px(ox), px(cy - 5.0)),
                point(px(ox), px(cy + 5.0)),
                1.5,
                theme.text_dim,
            );
            paint_line(
                window,
                point(px(ox + w), px(cy - 5.0)),
                point(px(ox + w), px(cy + 5.0)),
                1.5,
                theme.text_dim,
            );

            // Median tick and p95 tick.
            paint_line(
                window,
                point(px(x_med), px(cy - 7.0)),
                point(px(x_med), px(cy + 7.0)),
                2.5,
                theme.ping_fast,
            );
            paint_line(
                window,
                point(px(x_p95), px(cy - 6.0)),
                point(px(x_p95), px(cy + 6.0)),
                2.0,
                theme.ping_high,
            );

            // Avg diamond marker.
            let mut diamond = PathBuilder::fill();
            diamond.move_to(point(px(x_avg), px(cy - 5.5)));
            diamond.line_to(point(px(x_avg + 5.5), px(cy)));
            diamond.line_to(point(px(x_avg), px(cy + 5.5)));
            diamond.line_to(point(px(x_avg - 5.5), px(cy)));
            diamond.close();
            if let Ok(path) = diamond.build() {
                window.paint_path(path, theme.text);
            }
        },
    )
    .size_full()
}

fn paint_chart_grid(window: &mut Window, bounds: Bounds<Pixels>, theme: Palette) {
    let ox = f32::from(bounds.origin.x);
    let oy = f32::from(bounds.origin.y);
    let w = f32::from(bounds.size.width);
    let h = f32::from(bounds.size.height);
    if w < 12.0 || h < 12.0 {
        return;
    }

    // Horizontal dashed gridlines at 0%, 50%, 100%.
    let grid_style = DashStyle {
        dash: 4.0,
        gap: 4.0,
        width: GRID_LINE_WIDTH,
        color: theme.grid,
    };
    paint_dashed_h(window, ox, ox + w, oy + 0.5, grid_style);
    paint_dashed_h(window, ox, ox + w, oy + h * 0.5, grid_style);
    paint_line(
        window,
        point(px(ox), px(oy + h)),
        point(px(ox + w), px(oy + h)),
        GRID_LINE_WIDTH,
        theme.border,
    );

    // Vertical quarter gridlines.
    for q in 1..=3 {
        let x = ox + w * (q as f32 * 0.25);
        paint_dashed_v(window, x, oy, oy + h, grid_style);
    }
}

#[allow(clippy::too_many_arguments)]
fn paint_transfer_series(
    window: &mut Window,
    bounds: Bounds<Pixels>,
    samples: &[TransferSample],
    y_max: f64,
    x_max_s: f64,
    palette: SeriesPalette,
    theme: Palette,
    draw_area: bool,
    is_active: bool,
    pulse_phase: f32,
) {
    if samples.is_empty() || y_max <= 0.0 || x_max_s <= 0.0 {
        return;
    }

    let ox = f32::from(bounds.origin.x);
    let oy = f32::from(bounds.origin.y);
    let w = f32::from(bounds.size.width);
    let h = f32::from(bounds.size.height);

    let pts: Vec<Point<Pixels>> = samples
        .iter()
        .map(|s| {
            let x_frac = (s.elapsed_s / x_max_s).clamp(0.0, 1.0) as f32;
            let x = ox + x_frac * w;
            let y = value_to_y(s.mbps.max(0.0), y_max, oy, h);
            point(px(x), px(y))
        })
        .collect();

    // Area fill under the curve.
    if draw_area && pts.len() >= 2 {
        let mut fill = PathBuilder::fill();
        let bottom_y = px(oy + h);
        fill.move_to(point(pts[0].x, bottom_y));
        for pt in &pts {
            fill.line_to(*pt);
        }
        if let Some(last) = pts.last() {
            fill.line_to(point(last.x, bottom_y));
        }
        fill.close();
        if let Ok(path) = fill.build() {
            window.paint_path(
                path,
                linear_gradient(
                    180.0,
                    linear_color_stop(palette.fill_top, 0.0),
                    linear_color_stop(palette.fill_bottom, 1.0),
                ),
            );
        }
    }

    // Main curve stroke with horizontal gradient tint.
    if pts.len() >= 2 {
        let mut stroke = PathBuilder::stroke(px(CHART_LINE_WIDTH));
        for (idx, pt) in pts.iter().enumerate() {
            if idx == 0 {
                stroke.move_to(*pt);
            } else {
                stroke.line_to(*pt);
            }
        }
        if let Ok(path) = stroke.build() {
            window.paint_path(
                path,
                linear_gradient(
                    90.0,
                    linear_color_stop(palette.start, 0.0),
                    linear_color_stop(palette.end, 1.0),
                ),
            );
        }
    }

    // Peak highlight dot.
    if let Some((peak_idx, peak_sample)) = samples
        .iter()
        .enumerate()
        .max_by(|(_, a), (_, b)| a.mbps.total_cmp(&b.mbps))
        && peak_sample.mbps > 0.0
    {
        paint_circle(window, pts[peak_idx], DOT_RADIUS_PEAK, theme.peak_dot);
    }

    // Active live head pulsing dot.
    if is_active && let Some(&last) = pts.last() {
        let ring_r = DOT_RADIUS_HEAD + (DOT_RADIUS_PULSE - DOT_RADIUS_HEAD) * pulse_phase;
        paint_circle(
            window,
            last,
            ring_r,
            palette.end.alpha(0.32 * (1.0 - pulse_phase * 0.6)),
        );
        paint_circle(window, last, DOT_RADIUS_HEAD, theme.avg_line);
    }
}

fn value_to_y(val: f64, y_max: f64, origin_y: f32, height: f32) -> f32 {
    if !val.is_finite() || y_max <= 0.0 {
        return origin_y + height;
    }
    let norm = (val / y_max).clamp(0.0, 1.0) as f32;
    origin_y + (1.0 - norm) * height
}

fn polar(cx: f32, cy: f32, radius: f32, angle: f32) -> Point<Pixels> {
    point(px(cx + radius * angle.cos()), px(cy + radius * angle.sin()))
}

#[allow(clippy::too_many_arguments)]
fn paint_arc_segment(
    window: &mut Window,
    cx: f32,
    cy: f32,
    radius: f32,
    f0: f32,
    f1: f32,
    steps: usize,
    width: f32,
    color: gpui_kit::Hsla,
) {
    let mut builder = PathBuilder::stroke(px(width));
    let count = steps.max(1);
    for i in 0..=count {
        let frac = f0 + (f1 - f0) * (i as f32 / count as f32);
        let pt = polar(cx, cy, radius, PI + frac * PI);
        if i == 0 {
            builder.move_to(pt);
        } else {
            builder.line_to(pt);
        }
    }
    if let Ok(path) = builder.build() {
        window.paint_path(path, color);
    }
}

fn paint_line(
    window: &mut Window,
    a: Point<Pixels>,
    b: Point<Pixels>,
    width: f32,
    color: gpui_kit::Hsla,
) {
    let mut builder = PathBuilder::stroke(px(width));
    builder.move_to(a);
    builder.line_to(b);
    if let Ok(path) = builder.build() {
        window.paint_path(path, color);
    }
}

#[derive(Debug, Clone, Copy)]
struct DashStyle {
    dash: f32,
    gap: f32,
    width: f32,
    color: gpui_kit::Hsla,
}

fn paint_dashed_h(window: &mut Window, x_start: f32, x_end: f32, y: f32, style: DashStyle) {
    let mut x = x_start;
    while x < x_end {
        let seg_end = (x + style.dash).min(x_end);
        paint_line(
            window,
            point(px(x), px(y)),
            point(px(seg_end), px(y)),
            style.width,
            style.color,
        );
        x += style.dash + style.gap;
    }
}

fn paint_dashed_v(window: &mut Window, x: f32, y_start: f32, y_end: f32, style: DashStyle) {
    let mut y = y_start;
    while y < y_end {
        let seg_end = (y + style.dash).min(y_end);
        paint_line(
            window,
            point(px(x), px(y)),
            point(px(x), px(seg_end)),
            style.width,
            style.color,
        );
        y += style.dash + style.gap;
    }
}

fn paint_circle(window: &mut Window, center: Point<Pixels>, radius: f32, color: gpui_kit::Hsla) {
    let d = radius * 2.0;
    let b = Bounds::new(
        point(center.x - px(radius), center.y - px(radius)),
        size(px(d), px(d)),
    );
    window.paint_quad(quad(
        b,
        px(radius),
        color,
        px(0.0),
        gpui_kit::transparent_black(),
        Default::default(),
    ));
}
