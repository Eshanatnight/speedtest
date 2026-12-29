//! Persisted GUI preferences and summary/export formatters.

use std::env;
use std::fs;
use std::path::PathBuf;
use std::time::{SystemTime, UNIX_EPOCH};

use serde::{Deserialize, Serialize};
use speedtest_core::{
    BackendKind, Config, DEFAULT_DURATION_S, DEFAULT_PINGS, DEFAULT_STREAMS, ModelSnapshot,
    compute_bufferbloat_rating, compute_quality_rating, default_endpoint, format_location,
    format_speed,
};

/// Active visual theme for the desktop app.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default, Serialize, Deserialize)]
pub enum ThemeChoice {
    #[default]
    Dark,
    Light,
}

impl ThemeChoice {
    /// Toggles between dark and light themes.
    #[must_use]
    pub const fn toggled(self) -> Self {
        match self {
            Self::Dark => Self::Light,
            Self::Light => Self::Dark,
        }
    }

    /// Returns the short UI button label for switching to the opposite theme.
    #[must_use]
    pub const fn toggle_label(self) -> &'static str {
        match self {
            Self::Dark => "Light",
            Self::Light => "Dark",
        }
    }
}

/// Throughput display unit selection.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default, Serialize, Deserialize)]
pub enum DisplayUnit {
    #[default]
    Auto,
    Mbps,
    MBps,
}

impl DisplayUnit {
    /// Cycles through `Auto -> Mbps -> MB/s -> Auto`.
    #[must_use]
    pub const fn next(self) -> Self {
        match self {
            Self::Auto => Self::Mbps,
            Self::Mbps => Self::MBps,
            Self::MBps => Self::Auto,
        }
    }

    /// Returns the compact UI label.
    #[must_use]
    pub const fn label(self) -> &'static str {
        match self {
            Self::Auto => "Auto",
            Self::Mbps => "Mbps",
            Self::MBps => "MB/s",
        }
    }

    /// Formats a throughput value (given in Mbps) using this unit.
    #[must_use]
    pub fn format_speed(self, mbps: f64) -> String {
        match self {
            Self::Auto => format_speed(mbps),
            Self::Mbps => {
                if !mbps.is_finite() || mbps < 0.0 {
                    "0.00 Mbps".to_owned()
                } else {
                    format!("{mbps:.2} Mbps")
                }
            }
            Self::MBps => {
                if !mbps.is_finite() || mbps < 0.0 {
                    "0.00 MB/s".to_owned()
                } else {
                    format!("{:.2} MB/s", mbps / 8.0)
                }
            }
        }
    }
}

/// Controls whether sensitive network identifiers (IP, ISP) are redacted in UI/exports.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default, Serialize, Deserialize)]
pub enum PrivacyMode {
    #[default]
    Shown,
    Redacted,
}

impl PrivacyMode {
    /// Toggles between visible and redacted modes.
    #[must_use]
    pub const fn toggled(self) -> Self {
        match self {
            Self::Shown => Self::Redacted,
            Self::Redacted => Self::Shown,
        }
    }

    /// Returns whether sensitive identifiers should be hidden.
    #[must_use]
    pub const fn is_redacted(self) -> bool {
        matches!(self, Self::Redacted)
    }
}

/// Persisted GUI preferences stored as JSON under the user's config directory.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default)]
pub struct GuiPreferences {
    pub theme: ThemeChoice,
    pub unit: DisplayUnit,
    pub privacy: PrivacyMode,
    pub endpoint: String,
    pub ping_count: usize,
    pub stream_count: usize,
    pub phase_duration_s: u64,
    pub backend: BackendKind,
}

impl Default for GuiPreferences {
    fn default() -> Self {
        Self {
            theme: ThemeChoice::Dark,
            unit: DisplayUnit::Auto,
            privacy: PrivacyMode::Shown,
            endpoint: default_endpoint().to_owned(),
            ping_count: DEFAULT_PINGS,
            stream_count: DEFAULT_STREAMS,
            phase_duration_s: DEFAULT_DURATION_S,
            backend: BackendKind::Cloudflare,
        }
    }
}

impl GuiPreferences {
    /// Updates preference fields from the active [`Config`].
    pub fn sync_from_config(&mut self, cfg: &Config) {
        self.endpoint.clone_from(&cfg.endpoint);
        self.ping_count = cfg.ping_count;
        self.stream_count = cfg.stream_count;
        self.phase_duration_s = cfg.phase_duration.as_secs().max(1);
        self.backend = cfg.backend;
    }

    /// Builds a validated [`Config`] from these preferences, falling back to defaults if invalid.
    #[must_use]
    pub fn to_config(&self) -> Config {
        Config::builder()
            .endpoint(self.endpoint.clone())
            .ping_count(self.ping_count)
            .stream_count(self.stream_count)
            .phase_duration_secs(self.phase_duration_s)
            .backend(self.backend)
            .build()
            .unwrap_or_default()
    }
}

/// Returns the config file path for GUI preferences.
#[must_use]
pub fn preferences_path() -> Option<PathBuf> {
    if let Some(xdg) = env::var_os("XDG_CONFIG_HOME")
        && !xdg.is_empty()
    {
        return Some(PathBuf::from(xdg).join("speedtest").join("gui.json"));
    }
    env::var_os("HOME")
        .filter(|h| !h.is_empty())
        .map(|home| PathBuf::from(home).join(".config/speedtest/gui.json"))
}

/// Loads saved GUI preferences, returning defaults when missing or unreadable.
#[must_use]
pub fn load_preferences() -> GuiPreferences {
    let Some(path) = preferences_path() else {
        return GuiPreferences::default();
    };
    fs::read_to_string(path)
        .ok()
        .and_then(|text| serde_json::from_str(&text).ok())
        .unwrap_or_default()
}

/// Best-effort persistence of GUI preferences.
pub fn save_preferences(prefs: &GuiPreferences) {
    let Some(path) = preferences_path() else {
        return;
    };
    if let Some(parent) = path.parent() {
        let _ = fs::create_dir_all(parent);
    }
    if let Ok(json) = serde_json::to_string_pretty(prefs) {
        let _ = fs::write(path, json);
    }
}

/// Returns the default directory for exported JSON/CSV snapshots.
#[must_use]
pub fn export_dir() -> Option<PathBuf> {
    let home = env::var_os("HOME").filter(|h| !h.is_empty())?;
    let downloads = PathBuf::from(&home).join("Downloads");
    if downloads.is_dir() {
        Some(downloads)
    } else {
        Some(PathBuf::from(home))
    }
}

/// Writes an export file named `speedtest-<epoch>.<ext>` and returns its path.
///
/// # Errors
/// Returns an error description if no directory is available or the write fails.
pub fn write_export_file(extension: &str, contents: &str) -> Result<PathBuf, String> {
    let dir = export_dir().ok_or_else(|| "could not determine export directory".to_owned())?;
    let stamp = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map_or(0, |d| d.as_secs());
    let path = dir.join(format!("speedtest-{stamp}.{extension}"));
    fs::write(&path, contents)
        .map_err(|err| format!("failed to write {}: {err}", path.display()))?;
    Ok(path)
}

/// Formats a Markdown summary table for sharing test results.
#[must_use]
pub fn format_markdown_summary(
    snapshot: &ModelSnapshot,
    unit: DisplayUnit,
    privacy: PrivacyMode,
) -> String {
    let quality = compute_quality_rating(
        snapshot.latency.as_ref(),
        snapshot.download.as_ref(),
        snapshot.upload.as_ref(),
    );
    let bloat = compute_bufferbloat_rating(
        snapshot.latency.as_ref(),
        snapshot.download_loaded_latency.as_ref(),
        snapshot.upload_loaded_latency.as_ref(),
    );
    let isp = if privacy.is_redacted() {
        "Redacted".to_owned()
    } else if snapshot.metadata.isp.is_empty() {
        "—".to_owned()
    } else {
        snapshot.metadata.isp.clone()
    };
    let loc = format_location(&snapshot.metadata);
    let ping = snapshot.latency.map_or_else(
        || "N/A".to_owned(),
        |l| format!("{:.2} ms (jitter {:.2} ms)", l.avg_ms, l.jitter_ms),
    );
    let down = snapshot
        .download
        .map_or_else(|| "N/A".to_owned(), |d| unit.format_speed(d.mbps));
    let up = snapshot
        .upload
        .map_or_else(|| "N/A".to_owned(), |u| unit.format_speed(u.mbps));
    let grade = quality.map_or_else(|| "—".to_owned(), |q| format!("{} ({})", q.grade, q.label));
    let bloat_text = bloat.map_or_else(
        || "—".to_owned(),
        |b| format!("{} (+{:.1} ms)", b.grade, b.delta_ms),
    );
    format!(
        "| Metric | Value |\n| --- | --- |\n| Endpoint | `{}` |\n| ISP | {} |\n| Location | {} |\n| Download | **{}** |\n| Upload | **{}** |\n| Latency | {} |\n| Quality | {} |\n| Bufferbloat | {} |\n",
        snapshot.endpoint, isp, loc, down, up, ping, grade, bloat_text
    )
}

/// Formats a single-row CSV export string (with header).
#[must_use]
pub fn format_csv_export(snapshot: &ModelSnapshot, privacy: PrivacyMode) -> String {
    let esc = |s: &str| {
        if s.contains([',', '"', '\n', '\r']) {
            format!("\"{}\"", s.replace('"', "\"\""))
        } else {
            s.to_owned()
        }
    };
    let ip = if privacy.is_redacted() {
        ""
    } else {
        snapshot.metadata.ip.as_str()
    };
    let isp = if privacy.is_redacted() {
        ""
    } else {
        snapshot.metadata.isp.as_str()
    };
    let ping = snapshot
        .latency
        .map_or_else(String::new, |l| format!("{:.2}", l.avg_ms));
    let down = snapshot
        .download
        .map_or_else(String::new, |d| format!("{:.2}", d.mbps));
    let up = snapshot
        .upload
        .map_or_else(String::new, |u| format!("{:.2}", u.mbps));
    format!(
        "endpoint,ip,isp,colo,ping_avg_ms,download_mbps,upload_mbps\n{},{},{},{},{ping},{down},{up}\n",
        esc(&snapshot.endpoint),
        esc(ip),
        esc(isp),
        esc(&snapshot.metadata.colo),
    )
}

#[cfg(test)]
mod tests {
    use super::*;
    use speedtest_core::{LatencyStats, Metadata, TransferStats};

    #[test]
    fn display_unit_formats_speeds() {
        assert_eq!(DisplayUnit::Mbps.format_speed(80.0), "80.00 Mbps");
        assert_eq!(DisplayUnit::MBps.format_speed(80.0), "10.00 MB/s");
        assert_eq!(DisplayUnit::MBps.format_speed(-1.0), "0.00 MB/s");
    }

    #[test]
    fn markdown_and_csv_respect_privacy() {
        let snap = ModelSnapshot {
            endpoint: "https://speed.cloudflare.com".to_owned(),
            metadata: Metadata {
                ip: "203.0.113.10".to_owned(),
                isp: "SecretFiber".to_owned(),
                colo: "BOM".to_owned(),
                ..Metadata::default()
            },
            latency: Some(LatencyStats {
                avg_ms: 12.0,
                jitter_ms: 1.0,
                ..LatencyStats::default()
            }),
            download: Some(TransferStats {
                mbps: 160.0,
                ..TransferStats::default()
            }),
            upload: Some(TransferStats {
                mbps: 80.0,
                ..TransferStats::default()
            }),
            ..ModelSnapshot::default()
        };
        let md = format_markdown_summary(&snap, DisplayUnit::MBps, PrivacyMode::Redacted);
        assert!(md.contains("Redacted"));
        assert!(!md.contains("SecretFiber"));
        assert!(md.contains("20.00 MB/s"));

        let csv = format_csv_export(&snap, PrivacyMode::Redacted);
        assert!(!csv.contains("203.0.113.10"));
        assert!(csv.contains("160.00,80.00"));
    }
}
