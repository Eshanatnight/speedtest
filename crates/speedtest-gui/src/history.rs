//! Shared JSONL run history compatible with the `sp` CLI and TUI.

use std::env;
use std::fs::{self, OpenOptions};
use std::io::Write as _;
use std::path::PathBuf;
use std::time::{SystemTime, UNIX_EPOCH};

use serde::{Deserialize, Serialize};
use speedtest_core::{ModelSnapshot, compute_bufferbloat_rating, compute_quality_rating};

const MAX_DISPLAY_ENTRIES: usize = 12;

/// Single run history entry matching the JSONL schema written by `src/cli/storage.cpp`.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct HistoryEntry {
    #[serde(default)]
    pub timestamp: String,
    #[serde(default)]
    pub endpoint: String,
    #[serde(default)]
    pub colo: String,
    #[serde(default)]
    pub ping_avg_ms: f64,
    #[serde(default)]
    pub download_mbps: f64,
    #[serde(default)]
    pub upload_mbps: f64,
    #[serde(default)]
    pub grade: String,
    #[serde(default)]
    pub bloat_grade: String,
}

impl HistoryEntry {
    /// Builds a history record from a completed [`ModelSnapshot`].
    #[must_use]
    pub fn from_snapshot(snap: &ModelSnapshot) -> Self {
        let quality = compute_quality_rating(
            snap.latency.as_ref(),
            snap.download.as_ref(),
            snap.upload.as_ref(),
        );
        let bloat = compute_bufferbloat_rating(
            snap.latency.as_ref(),
            snap.download_loaded_latency.as_ref(),
            snap.upload_loaded_latency.as_ref(),
        );
        let secs = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .map_or(0, |d| d.as_secs());
        Self {
            timestamp: format_unix_iso(secs),
            endpoint: snap.endpoint.clone(),
            colo: snap.metadata.colo.clone(),
            ping_avg_ms: snap.latency.map_or(0.0, |l| l.avg_ms),
            download_mbps: snap.download.map_or(0.0, |d| d.mbps),
            upload_mbps: snap.upload.map_or(0.0, |u| u.mbps),
            grade: quality.map_or_else(String::new, |q| q.grade.to_owned()),
            bloat_grade: bloat.map_or_else(String::new, |b| b.grade.to_owned()),
        }
    }
}

/// Returns the shared JSONL history file path (`$XDG_STATE_HOME/speedtest/history.jsonl`).
#[must_use]
pub fn history_path() -> Option<PathBuf> {
    if let Some(xdg) = env::var_os("XDG_STATE_HOME")
        && !xdg.is_empty()
    {
        return Some(PathBuf::from(xdg).join("speedtest").join("history.jsonl"));
    }
    env::var_os("HOME")
        .filter(|h| !h.is_empty())
        .map(|home| PathBuf::from(home).join(".local/state/speedtest/history.jsonl"))
}

/// Loads up to the most recent `MAX_DISPLAY_ENTRIES` history records (newest first).
#[must_use]
pub fn load_history() -> Vec<HistoryEntry> {
    let Some(path) = history_path() else {
        return Vec::new();
    };
    let Ok(text) = fs::read_to_string(path) else {
        return Vec::new();
    };
    parse_history_jsonl(&text, MAX_DISPLAY_ENTRIES)
}

/// Parses JSONL lines into newest-first [`HistoryEntry`] items, skipping malformed lines.
#[must_use]
pub fn parse_history_jsonl(text: &str, max_entries: usize) -> Vec<HistoryEntry> {
    let mut entries: Vec<HistoryEntry> = text
        .lines()
        .filter_map(|line| serde_json::from_str::<HistoryEntry>(line.trim()).ok())
        .collect();
    if entries.len() > max_entries {
        entries.drain(..entries.len() - max_entries);
    }
    entries.reverse();
    entries
}

/// Appends a completed snapshot to the shared JSONL history file (best-effort).
pub fn append_history(snap: &ModelSnapshot) -> Option<HistoryEntry> {
    let entry = HistoryEntry::from_snapshot(snap);
    let path = history_path()?;
    if let Some(parent) = path.parent() {
        let _ = fs::create_dir_all(parent);
    }
    if let Ok(mut file) = OpenOptions::new().create(true).append(true).open(path)
        && let Ok(line) = serde_json::to_string(&entry)
    {
        let _ = writeln!(file, "{line}");
    }
    Some(entry)
}

/// Minimal Howard Hinnant civil-from-days UTC ISO-8601 formatter (avoids extra crates).
fn format_unix_iso(unix_secs: u64) -> String {
    let days = (unix_secs / 86_400) as i64;
    let sod = unix_secs % 86_400;
    let hour = sod / 3_600;
    let min = (sod % 3_600) / 60;
    let sec = sod % 60;

    let z = days + 719_468;
    let era = if z >= 0 { z } else { z - 146_096 } / 146_097;
    let doe = (z - era * 146_097) as u64;
    let yoe = (doe - doe / 1_460 + doe / 36_524 - doe / 146_096) / 365;
    let mut year = yoe as i64 + era * 400;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let day = doy - (153 * mp + 2) / 5 + 1;
    let month = if mp < 10 { mp + 3 } else { mp - 9 };
    if month <= 2 {
        year += 1;
    }
    format!("{year:04}-{month:02}-{day:02}T{hour:02}:{min:02}:{sec:02}Z")
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_jsonl_newest_first_and_skips_bad_lines() {
        let input = concat!(
            "{\"timestamp\":\"t1\",\"colo\":\"DEL\",\"ping_avg_ms\":20,\"download_mbps\":100,\"upload_mbps\":50}\n",
            "not json\n",
            "{\"timestamp\":\"t2\",\"colo\":\"BOM\",\"ping_avg_ms\":10,\"download_mbps\":250,\"upload_mbps\":90,\"grade\":\"A+\",\"bloat_grade\":\"A\"}\n"
        );
        let parsed = parse_history_jsonl(input, 10);
        assert_eq!(parsed.len(), 2);
        assert_eq!(parsed[0].colo, "BOM");
        assert_eq!(parsed[0].bloat_grade, "A");
        assert_eq!(parsed[1].colo, "DEL");
    }

    #[test]
    fn formats_unix_epoch_iso() {
        assert_eq!(format_unix_iso(0), "1970-01-01T00:00:00Z");
        assert_eq!(format_unix_iso(1_700_000_000), "2023-11-14T22:13:20Z");
    }
}
