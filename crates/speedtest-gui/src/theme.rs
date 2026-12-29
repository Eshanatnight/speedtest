//! Color palette and series styling for the speed test desktop interface.

use gpui_kit::{Hsla, rgb};
use speedtest_core::Phase;

/// Color gradient stops and accents for a single throughput series.
#[derive(Debug, Clone, Copy)]
pub struct SeriesPalette {
    pub start: Hsla,
    pub mid: Hsla,
    pub end: Hsla,
    pub fill_top: Hsla,
    pub fill_bottom: Hsla,
    pub border_active: Hsla,
}

/// Application color tokens derived from the terminal dashboard palette.
#[derive(Debug, Clone, Copy)]
pub struct Palette {
    pub bg: Hsla,
    pub surface: Hsla,
    pub surface_elevated: Hsla,
    pub border: Hsla,
    pub border_subtle: Hsla,
    pub grid: Hsla,
    pub track: Hsla,
    pub text: Hsla,
    pub text_muted: Hsla,
    pub text_dim: Hsla,
    pub avg_line: Hsla,
    pub peak_dot: Hsla,
    pub ok: Hsla,
    pub warn: Hsla,
    pub bad: Hsla,
    pub ping_fast: Hsla,
    pub ping_mid: Hsla,
    pub ping_high: Hsla,
    pub ping_line: Hsla,
    pub download: SeriesPalette,
    pub upload: SeriesPalette,
}

impl Palette {
    /// Returns the default dark dashboard palette.
    pub fn dark() -> Self {
        let dl_start: Hsla = rgb(0x10B981).into();
        let dl_mid: Hsla = rgb(0x2DD4BF).into();
        let dl_end: Hsla = rgb(0x38BDF8).into();

        let ul_start: Hsla = rgb(0x818CF8).into();
        let ul_mid: Hsla = rgb(0xC084FC).into();
        let ul_end: Hsla = rgb(0xF472B6).into();

        Self {
            bg: rgb(0x0B0F17).into(),
            surface: rgb(0x111827).into(),
            surface_elevated: rgb(0x172033).into(),
            border: rgb(0x263244).into(),
            border_subtle: rgb(0x1E293B).into(),
            grid: rgb(0x334155).alpha(0.42).into(),
            track: rgb(0x273244).into(),
            text: rgb(0xF1F5F9).into(),
            text_muted: rgb(0x94A3B8).into(),
            text_dim: rgb(0x64748B).into(),
            avg_line: rgb(0xE2E8F0).alpha(0.75).into(),
            peak_dot: rgb(0xFDE047).into(),
            ok: rgb(0x10B981).into(),
            warn: rgb(0xFBBF24).into(),
            bad: rgb(0xF87171).into(),
            ping_fast: rgb(0x34D399).into(),
            ping_mid: rgb(0xFBBF24).into(),
            ping_high: rgb(0xFB7185).into(),
            ping_line: rgb(0xFDD258).into(),
            download: SeriesPalette {
                start: dl_start,
                mid: dl_mid,
                end: dl_end,
                fill_top: dl_mid.alpha(0.28),
                fill_bottom: dl_start.alpha(0.02),
                border_active: dl_mid.alpha(0.68),
            },
            upload: SeriesPalette {
                start: ul_start,
                mid: ul_mid,
                end: ul_end,
                fill_top: ul_mid.alpha(0.28),
                fill_bottom: ul_start.alpha(0.02),
                border_active: ul_mid.alpha(0.68),
            },
        }
    }

    /// Returns a high-contrast light dashboard palette.
    pub fn light() -> Self {
        let dl_start: Hsla = rgb(0x059669).into();
        let dl_mid: Hsla = rgb(0x0D9488).into();
        let dl_end: Hsla = rgb(0x0284C7).into();

        let ul_start: Hsla = rgb(0x4F46E5).into();
        let ul_mid: Hsla = rgb(0x9333EA).into();
        let ul_end: Hsla = rgb(0xDB2777).into();

        Self {
            bg: rgb(0xF8FAFC).into(),
            surface: rgb(0xFFFFFF).into(),
            surface_elevated: rgb(0xF1F5F9).into(),
            border: rgb(0xCBD5E1).into(),
            border_subtle: rgb(0xE2E8F0).into(),
            grid: rgb(0x94A3B8).alpha(0.35).into(),
            track: rgb(0xE2E8F0).into(),
            text: rgb(0x0F172A).into(),
            text_muted: rgb(0x475569).into(),
            text_dim: rgb(0x64748B).into(),
            avg_line: rgb(0x334155).alpha(0.70).into(),
            peak_dot: rgb(0xCA8A04).into(),
            ok: rgb(0x059669).into(),
            warn: rgb(0xD97706).into(),
            bad: rgb(0xDC2626).into(),
            ping_fast: rgb(0x059669).into(),
            ping_mid: rgb(0xD97706).into(),
            ping_high: rgb(0xE11D48).into(),
            ping_line: rgb(0xB45309).into(),
            download: SeriesPalette {
                start: dl_start,
                mid: dl_mid,
                end: dl_end,
                fill_top: dl_mid.alpha(0.22),
                fill_bottom: dl_start.alpha(0.02),
                border_active: dl_mid.alpha(0.68),
            },
            upload: SeriesPalette {
                start: ul_start,
                mid: ul_mid,
                end: ul_end,
                fill_top: ul_mid.alpha(0.22),
                fill_bottom: ul_start.alpha(0.02),
                border_active: ul_mid.alpha(0.68),
            },
        }
    }

    pub fn phase_color(&self, phase: Phase) -> Hsla {
        match phase {
            Phase::Complete => self.ok,
            Phase::Failed => self.bad,
            Phase::Cancelled | Phase::Ping => self.ping_mid,
            Phase::Download => self.download.mid,
            Phase::Upload => self.upload.mid,
            Phase::Idle | Phase::Metadata => self.download.end,
            _ => self.text_muted,
        }
    }

    pub fn grade_color(&self, grade: &str) -> Hsla {
        match grade {
            "A+" | "A" => self.ok,
            "B" => self.download.end,
            "C" => self.warn,
            _ => self.bad,
        }
    }

    pub fn rtt_color(&self, rtt_ms: f64, avg_ms: f64) -> Hsla {
        if rtt_ms <= (avg_ms * 1.15).max(30.0) {
            self.ping_fast
        } else if rtt_ms <= (avg_ms * 1.45).max(80.0) {
            self.ping_mid
        } else {
            self.ping_high
        }
    }
}

/// Linearly interpolates between three color stops across `t` in `[0, 1]`.
pub fn interpolate_triple(t: f32, start: Hsla, mid: Hsla, end: Hsla) -> Hsla {
    let clamped = t.clamp(0.0, 1.0);
    if clamped <= 0.5 {
        lerp_hsla(start, mid, clamped * 2.0)
    } else {
        lerp_hsla(mid, end, (clamped - 0.5) * 2.0)
    }
}

fn lerp_hsla(a: Hsla, b: Hsla, t: f32) -> Hsla {
    let mut dh = b.h - a.h;
    if dh > 0.5 {
        dh -= 1.0;
    } else if dh < -0.5 {
        dh += 1.0;
    }
    Hsla {
        h: (a.h + dh * t).rem_euclid(1.0),
        s: a.s + (b.s - a.s) * t,
        l: a.l + (b.l - a.l) * t,
        a: a.a + (b.a - a.a) * t,
    }
}
