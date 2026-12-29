//! Safe Rust interface to the C++23 `speedtest_core` and `speedtest_network` libraries.

pub mod config;
mod sys;

pub use config::{
    BackendKind, ConfigBuilder, DEFAULT_CONNECT_TIMEOUT_S, DEFAULT_DURATION_S, DEFAULT_PINGS,
    DEFAULT_STREAMS, EndpointUrl, IpVersion, MAX_DURATION_S, MAX_PINGS, MAX_STREAMS,
    MIN_DURATION_S, MIN_PINGS, MIN_STREAMS, PhaseDuration, PingCount, StreamCount,
};

use std::ffi::{CStr, CString, c_char, c_void};
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::ptr::NonNull;
use std::time::Duration;

use sys::{
    SP_BACKEND_CLOUDFLARE, SP_BACKEND_GENERIC, SP_BACKEND_LIBRESPEED, SP_ERROR_CANCELLED,
    SP_ERROR_INTERNAL, SP_ERROR_INVALID_ARGUMENT, SP_ERROR_NETWORK, SP_ERROR_TERMINAL,
    SP_EVENT_CANCELLED, SP_EVENT_DOWNLOAD_PROGRESSED, SP_EVENT_FAILED, SP_EVENT_FINISHED,
    SP_EVENT_LOADED_LATENCY, SP_EVENT_METADATA_RECEIVED, SP_EVENT_PHASE_CHANGED,
    SP_EVENT_PING_SAMPLED, SP_EVENT_UPLOAD_PROGRESSED, SP_IP_AUTO, SP_IP_V4, SP_IP_V6,
    SP_PHASE_CANCELLED, SP_PHASE_COMPLETE, SP_PHASE_DOWNLOAD, SP_PHASE_FAILED, SP_PHASE_IDLE,
    SP_PHASE_METADATA, SP_PHASE_PING, SP_PHASE_UPLOAD, SP_RUN_BUSY, SP_RUN_CANCELLED,
    SP_RUN_COMPLETED, SP_RUN_ERROR, SpBufferbloatRating, SpConfig, SpEvent, SpLatencyStats,
    SpMetadata, SpModel, SpQualityRating, SpRunner, SpSnapshot, SpTransferSample, SpTransferStats,
};

const FORMAT_BUF_CAP: usize = 256;
const ERROR_BUF_CAP: usize = 512;
const URL_BUF_CAP: usize = 2048;

/// Error returned by the speed test core library.
#[derive(Debug, Clone, PartialEq, Eq, thiserror::Error)]
#[cfg_attr(feature = "serde", derive(serde::Serialize, serde::Deserialize))]
#[error("{message}")]
pub struct SpeedTestError {
    kind: ErrorKind,
    message: String,
}

impl SpeedTestError {
    pub(crate) fn invalid_argument(message: impl Into<String>) -> Self {
        Self {
            kind: ErrorKind::InvalidArgument,
            message: message.into(),
        }
    }

    /// Returns the category of failure.
    #[must_use]
    pub fn kind(&self) -> ErrorKind {
        self.kind
    }

    /// Returns the human-readable error message.
    #[must_use]
    pub fn message(&self) -> &str {
        &self.message
    }
}

/// High-level error classification mirroring `speedtest::ErrorKind`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
#[cfg_attr(feature = "serde", derive(serde::Serialize, serde::Deserialize))]
#[non_exhaustive]
pub enum ErrorKind {
    InvalidArgument,
    Network,
    Terminal,
    Cancelled,
    Internal,
}

impl ErrorKind {
    fn from_raw(raw: u8) -> Self {
        match raw {
            SP_ERROR_INVALID_ARGUMENT => Self::InvalidArgument,
            SP_ERROR_NETWORK => Self::Network,
            SP_ERROR_TERMINAL => Self::Terminal,
            SP_ERROR_CANCELLED => Self::Cancelled,
            SP_ERROR_INTERNAL => Self::Internal,
            _ => Self::Internal,
        }
    }

    fn to_raw(self) -> u8 {
        match self {
            Self::InvalidArgument => SP_ERROR_INVALID_ARGUMENT,
            Self::Network => SP_ERROR_NETWORK,
            Self::Terminal => SP_ERROR_TERMINAL,
            Self::Cancelled => SP_ERROR_CANCELLED,
            Self::Internal => SP_ERROR_INTERNAL,
        }
    }
}

/// Current execution phase mirroring `speedtest::Phase`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default)]
#[cfg_attr(feature = "serde", derive(serde::Serialize, serde::Deserialize))]
#[non_exhaustive]
pub enum Phase {
    #[default]
    Idle,
    Metadata,
    Ping,
    Download,
    Upload,
    Complete,
    Failed,
    Cancelled,
}

impl Phase {
    fn from_raw(raw: u8) -> Self {
        match raw {
            SP_PHASE_METADATA => Self::Metadata,
            SP_PHASE_PING => Self::Ping,
            SP_PHASE_DOWNLOAD => Self::Download,
            SP_PHASE_UPLOAD => Self::Upload,
            SP_PHASE_COMPLETE => Self::Complete,
            SP_PHASE_FAILED => Self::Failed,
            SP_PHASE_CANCELLED => Self::Cancelled,
            _ => Self::Idle,
        }
    }

    fn to_raw(self) -> u8 {
        match self {
            Self::Idle => SP_PHASE_IDLE,
            Self::Metadata => SP_PHASE_METADATA,
            Self::Ping => SP_PHASE_PING,
            Self::Download => SP_PHASE_DOWNLOAD,
            Self::Upload => SP_PHASE_UPLOAD,
            Self::Complete => SP_PHASE_COMPLETE,
            Self::Failed => SP_PHASE_FAILED,
            Self::Cancelled => SP_PHASE_CANCELLED,
        }
    }

    /// Returns whether a measurement phase is actively running.
    #[must_use]
    pub fn is_running(self) -> bool {
        matches!(
            self,
            Self::Metadata | Self::Ping | Self::Download | Self::Upload
        )
    }

    /// Returns the human-readable label from the C++ core library.
    #[must_use]
    pub fn label(self) -> &'static str {
        // SAFETY: `sp_phase_label` always returns a valid pointer to a static NUL-terminated UTF-8 literal.
        unsafe { cstr_static(sys::sp_phase_label(self.to_raw())) }
    }
}

impl std::fmt::Display for Phase {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(self.label())
    }
}

/// Terminal outcome of a [`Runner::run`] invocation.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum RunOutcome {
    /// All requested phases completed successfully.
    Completed,
    /// The run was cancelled before completing.
    Cancelled,
}

/// Configuration for a speed test run.
#[derive(Debug, Clone, PartialEq, Eq)]
#[cfg_attr(feature = "serde", derive(serde::Serialize, serde::Deserialize))]
pub struct Config {
    pub endpoint: String,
    pub ping_count: usize,
    pub stream_count: usize,
    pub phase_duration: Duration,
    pub connect_timeout: Duration,
    pub ip_version: IpVersion,
    pub backend: BackendKind,
    pub run_latency: bool,
    pub run_download: bool,
    pub run_upload: bool,
    pub proxy: Option<String>,
    pub interface_name: Option<String>,
    pub headers: Vec<String>,
}

impl Default for Config {
    fn default() -> Self {
        Self::new()
    }
}

impl Config {
    /// Creates a [`ConfigBuilder`] initialized with default settings.
    #[must_use]
    pub fn builder() -> ConfigBuilder {
        ConfigBuilder::new()
    }

    /// Creates the default speed test configuration (10 pings, 4 streams, 8s per phase).
    #[must_use]
    pub fn new() -> Self {
        Self {
            endpoint: default_endpoint().to_owned(),
            ping_count: 10,
            stream_count: 4,
            phase_duration: Duration::from_secs(8),
            connect_timeout: Duration::from_secs(10),
            ip_version: IpVersion::Auto,
            backend: BackendKind::Cloudflare,
            run_latency: true,
            run_download: true,
            run_upload: true,
            proxy: None,
            interface_name: None,
            headers: Vec::new(),
        }
    }

    /// Returns the quick preset (5 pings, 2 streams, 4s per phase).
    #[must_use]
    pub fn quick(endpoint: String) -> Self {
        Self {
            endpoint,
            ping_count: 5,
            stream_count: 2,
            phase_duration: Duration::from_secs(4),
            connect_timeout: Duration::from_secs(10),
            ip_version: IpVersion::Auto,
            backend: BackendKind::Cloudflare,
            run_latency: true,
            run_download: true,
            run_upload: true,
            proxy: None,
            interface_name: None,
            headers: Vec::new(),
        }
    }

    fn with_c_config<R>(&self, f: impl FnOnce(&SpConfig) -> R) -> Result<R, SpeedTestError> {
        let c_endpoint = CString::new(self.endpoint.as_str())
            .map_err(|_| SpeedTestError::invalid_argument("endpoint contains an interior NUL"))?;
        let c_proxy = self
            .proxy
            .as_deref()
            .filter(|s| !s.is_empty())
            .map(CString::new)
            .transpose()
            .map_err(|_| SpeedTestError::invalid_argument("proxy contains an interior NUL"))?;
        let c_iface = self
            .interface_name
            .as_deref()
            .filter(|s| !s.is_empty())
            .map(CString::new)
            .transpose()
            .map_err(|_| SpeedTestError::invalid_argument("interface contains an interior NUL"))?;
        let c_headers: Vec<CString> = self
            .headers
            .iter()
            .map(|h| {
                CString::new(h.as_str()).map_err(|_| {
                    SpeedTestError::invalid_argument("header contains an interior NUL")
                })
            })
            .collect::<Result<_, _>>()?;
        let header_ptrs: Vec<*const c_char> = c_headers.iter().map(|h| h.as_ptr()).collect();
        let ip_version = match self.ip_version {
            IpVersion::Auto => SP_IP_AUTO,
            IpVersion::V4 => SP_IP_V4,
            IpVersion::V6 => SP_IP_V6,
        };
        let backend = match self.backend {
            BackendKind::Cloudflare => SP_BACKEND_CLOUDFLARE,
            BackendKind::LibreSpeed => SP_BACKEND_LIBRESPEED,
            BackendKind::Generic => SP_BACKEND_GENERIC,
        };
        let raw = SpConfig {
            endpoint: c_endpoint.as_ptr(),
            ping_count: self.ping_count,
            stream_count: self.stream_count,
            phase_duration_s: self.phase_duration.as_secs().max(1),
            connect_timeout_s: usize::try_from(self.connect_timeout.as_secs()).unwrap_or(10),
            ip_version,
            backend,
            skip_latency: u8::from(!self.run_latency),
            skip_download: u8::from(!self.run_download),
            skip_upload: u8::from(!self.run_upload),
            _pad: [0; 3],
            proxy: c_proxy.as_deref().map_or(std::ptr::null(), CStr::as_ptr),
            interface_name: c_iface.as_deref().map_or(std::ptr::null(), CStr::as_ptr),
            headers: if header_ptrs.is_empty() {
                std::ptr::null()
            } else {
                header_ptrs.as_ptr()
            },
            headers_len: header_ptrs.len(),
        };
        Ok(f(&raw))
    }
}

/// Network and server metadata discovered during a test.
#[derive(Debug, Clone, PartialEq, Default)]
#[cfg_attr(feature = "serde", derive(serde::Serialize, serde::Deserialize))]
pub struct Metadata {
    pub ip: String,
    pub isp: String,
    pub city: String,
    pub region: String,
    pub country: String,
    pub colo: String,
    pub server_ip: String,
    pub http_version: String,
    pub dns_ms: f64,
    pub tcp_connect_ms: f64,
    pub tls_handshake_ms: f64,
}

impl Metadata {
    fn from_raw(raw: &SpMetadata) -> Self {
        // SAFETY: callers ensure all non-null pointers are valid NUL-terminated strings for the call.
        unsafe {
            Self {
                ip: cstr_owned(raw.ip),
                isp: cstr_owned(raw.isp),
                city: cstr_owned(raw.city),
                region: cstr_owned(raw.region),
                country: cstr_owned(raw.country),
                colo: cstr_owned(raw.colo),
                server_ip: cstr_owned(raw.server_ip),
                http_version: cstr_owned(raw.http_version),
                dns_ms: raw.dns_ms,
                tcp_connect_ms: raw.tcp_connect_ms,
                tls_handshake_ms: raw.tls_handshake_ms,
            }
        }
    }

    fn with_c_metadata<R>(&self, f: impl FnOnce(&SpMetadata) -> R) -> R {
        let ip = cstring_lossy(&self.ip);
        let isp = cstring_lossy(&self.isp);
        let city = cstring_lossy(&self.city);
        let region = cstring_lossy(&self.region);
        let country = cstring_lossy(&self.country);
        let colo = cstring_lossy(&self.colo);
        let server_ip = cstring_lossy(&self.server_ip);
        let http_version = cstring_lossy(&self.http_version);
        let raw = SpMetadata {
            ip: ip.as_ptr(),
            isp: isp.as_ptr(),
            city: city.as_ptr(),
            region: region.as_ptr(),
            country: country.as_ptr(),
            colo: colo.as_ptr(),
            server_ip: server_ip.as_ptr(),
            http_version: http_version.as_ptr(),
            dns_ms: self.dns_ms,
            tcp_connect_ms: self.tcp_connect_ms,
            tls_handshake_ms: self.tls_handshake_ms,
        };
        f(&raw)
    }
}

/// A single throughput sample captured during a download or upload phase.
#[derive(Debug, Clone, Copy, PartialEq, Default)]
#[cfg_attr(feature = "serde", derive(serde::Serialize, serde::Deserialize))]
pub struct TransferSample {
    pub elapsed_s: f64,
    pub bytes: u64,
    pub mbps: f64,
}

impl From<SpTransferSample> for TransferSample {
    fn from(raw: SpTransferSample) -> Self {
        Self {
            elapsed_s: raw.elapsed_s,
            bytes: raw.bytes,
            mbps: raw.mbps,
        }
    }
}

impl From<TransferSample> for SpTransferSample {
    fn from(val: TransferSample) -> Self {
        Self {
            elapsed_s: val.elapsed_s,
            bytes: val.bytes,
            mbps: val.mbps,
        }
    }
}

/// Aggregated latency metrics computed by the C++ core library.
#[derive(Debug, Clone, Copy, PartialEq, Default)]
#[cfg_attr(feature = "serde", derive(serde::Serialize, serde::Deserialize))]
pub struct LatencyStats {
    pub min_ms: f64,
    pub avg_ms: f64,
    pub median_ms: f64,
    pub p95_ms: f64,
    pub max_ms: f64,
    pub jitter_ms: f64,
    pub sent: usize,
    pub received: usize,
    pub packet_loss_pct: f64,
}

impl From<SpLatencyStats> for LatencyStats {
    fn from(raw: SpLatencyStats) -> Self {
        Self {
            min_ms: raw.min_ms,
            avg_ms: raw.avg_ms,
            median_ms: raw.median_ms,
            p95_ms: raw.p95_ms,
            max_ms: raw.max_ms,
            jitter_ms: raw.jitter_ms,
            sent: raw.sent,
            received: raw.received,
            packet_loss_pct: raw.packet_loss_pct,
        }
    }
}

impl From<LatencyStats> for SpLatencyStats {
    fn from(val: LatencyStats) -> Self {
        Self {
            min_ms: val.min_ms,
            avg_ms: val.avg_ms,
            median_ms: val.median_ms,
            p95_ms: val.p95_ms,
            max_ms: val.max_ms,
            jitter_ms: val.jitter_ms,
            sent: val.sent,
            received: val.received,
            packet_loss_pct: val.packet_loss_pct,
        }
    }
}

/// Aggregated download or upload throughput metrics computed by the C++ core library.
#[derive(Debug, Clone, Copy, PartialEq, Default)]
#[cfg_attr(feature = "serde", derive(serde::Serialize, serde::Deserialize))]
pub struct TransferStats {
    pub mbps: f64,
    pub peak_mbps: f64,
    pub bytes: u64,
    pub elapsed_s: f64,
}

impl From<SpTransferStats> for TransferStats {
    fn from(raw: SpTransferStats) -> Self {
        Self {
            mbps: raw.mbps,
            peak_mbps: raw.peak_mbps,
            bytes: raw.bytes,
            elapsed_s: raw.elapsed_s,
        }
    }
}

impl From<TransferStats> for SpTransferStats {
    fn from(val: TransferStats) -> Self {
        Self {
            mbps: val.mbps,
            peak_mbps: val.peak_mbps,
            bytes: val.bytes,
            elapsed_s: val.elapsed_s,
        }
    }
}

/// Connection quality grade returned by the C++ core library.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct QualityRating {
    pub grade: &'static str,
    pub label: &'static str,
}

/// Bufferbloat grade computed from unloaded vs. loaded latency.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct BufferbloatRating {
    pub grade: &'static str,
    pub label: &'static str,
    pub delta_ms: f64,
}

/// Owned event emitted during a speed test run.
#[derive(Debug, Clone, PartialEq)]
#[non_exhaustive]
pub enum Event {
    PhaseChanged(Phase),
    MetadataReceived(Metadata),
    PingSampled {
        rtt_ms: Option<f64>,
        sequence: usize,
        total: usize,
    },
    LoadedLatency {
        phase: Phase,
        rtt_ms: f64,
    },
    DownloadProgressed {
        sample: TransferSample,
        progress: f64,
    },
    UploadProgressed {
        sample: TransferSample,
        progress: f64,
    },
    Finished,
    Failed(SpeedTestError),
    Cancelled,
}

impl Event {
    fn from_raw(raw: &SpEvent) -> Option<Self> {
        match raw.kind {
            SP_EVENT_PHASE_CHANGED => Some(Self::PhaseChanged(Phase::from_raw(raw.phase))),
            SP_EVENT_METADATA_RECEIVED => {
                Some(Self::MetadataReceived(Metadata::from_raw(&raw.metadata)))
            }
            SP_EVENT_PING_SAMPLED => Some(Self::PingSampled {
                rtt_ms: (raw.has_rtt != 0).then_some(raw.rtt_ms),
                sequence: raw.ping_seq,
                total: raw.ping_total,
            }),
            SP_EVENT_LOADED_LATENCY => Some(Self::LoadedLatency {
                phase: Phase::from_raw(raw.phase),
                rtt_ms: raw.rtt_ms,
            }),
            SP_EVENT_DOWNLOAD_PROGRESSED => Some(Self::DownloadProgressed {
                sample: raw.sample.into(),
                progress: raw.progress,
            }),
            SP_EVENT_UPLOAD_PROGRESSED => Some(Self::UploadProgressed {
                sample: raw.sample.into(),
                progress: raw.progress,
            }),
            SP_EVENT_FINISHED => Some(Self::Finished),
            SP_EVENT_FAILED => {
                // SAFETY: `error_message` is either null or a valid NUL-terminated string for the callback.
                let message = unsafe { cstr_owned(raw.error_message) };
                Some(Self::Failed(SpeedTestError {
                    kind: ErrorKind::from_raw(raw.error_kind),
                    message,
                }))
            }
            SP_EVENT_CANCELLED => Some(Self::Cancelled),
            _ => None,
        }
    }
}

/// Owned snapshot of the C++ Elm `speedtest::Model`.
#[derive(Debug, Clone, PartialEq, Default)]
#[cfg_attr(feature = "serde", derive(serde::Serialize, serde::Deserialize))]
pub struct ModelSnapshot {
    pub phase: Phase,
    pub run_id: usize,
    pub stream_count: usize,
    pub phase_duration_s: u64,
    pub endpoint: String,
    pub metadata: Metadata,
    pub pings_sent: usize,
    pub pings_total: usize,
    pub ping_samples_ms: Vec<f64>,
    pub latency: Option<LatencyStats>,
    pub download_loaded_latency: Option<LatencyStats>,
    pub upload_loaded_latency: Option<LatencyStats>,
    pub download_progress: f64,
    pub download_current_mbps: f64,
    pub download_bytes: u64,
    pub download_elapsed_s: f64,
    pub download_samples: Vec<TransferSample>,
    pub download: Option<TransferStats>,
    pub upload_progress: f64,
    pub upload_current_mbps: f64,
    pub upload_bytes: u64,
    pub upload_elapsed_s: f64,
    pub upload_samples: Vec<TransferSample>,
    pub upload: Option<TransferStats>,
    pub error: Option<SpeedTestError>,
}

/// Owned wrapper around the C++ `speedtest::Model` and `speedtest::update`.
pub struct Model {
    ptr: NonNull<SpModel>,
}

// SAFETY: `SpModel` is uniquely owned by `Model` and has no thread-local state.
unsafe impl Send for Model {}

impl Model {
    /// Creates a new model initialized with `config`.
    ///
    /// # Errors
    /// Returns an error if `config.endpoint` contains an interior NUL byte or allocation fails.
    pub fn new(config: &Config) -> Result<Self, SpeedTestError> {
        let raw_ptr = config.with_c_config(|raw| {
            // SAFETY: `raw` points to a valid `SpConfig` for the duration of the call.
            unsafe { sys::sp_model_create(raw) }
        })?;
        let ptr = NonNull::new(raw_ptr).ok_or_else(|| SpeedTestError {
            kind: ErrorKind::Internal,
            message: "failed to allocate speedtest model".to_owned(),
        })?;
        Ok(Self { ptr })
    }

    /// Resets the model for a new run, incrementing `run_id` and entering [`Phase::Metadata`].
    ///
    /// # Errors
    /// Returns an error if `config.endpoint` contains an interior NUL byte.
    pub fn reset(&mut self, config: &Config) -> Result<(), SpeedTestError> {
        config.with_c_config(|raw| {
            // SAFETY: `self.ptr` is valid and `raw` points to a valid `SpConfig`.
            unsafe { sys::sp_model_reset(self.ptr.as_ptr(), raw) };
        })
    }

    /// Applies an [`Event`] via the C++ Elm `update()` function.
    pub fn apply(&mut self, event: &Event) {
        match event {
            Event::PhaseChanged(phase) => {
                let raw = SpEvent {
                    kind: SP_EVENT_PHASE_CHANGED,
                    phase: phase.to_raw(),
                    ..SpEvent::default()
                };
                self.apply_raw(&raw);
            }
            Event::MetadataReceived(meta) => {
                meta.with_c_metadata(|c_meta| {
                    let raw = SpEvent {
                        kind: SP_EVENT_METADATA_RECEIVED,
                        metadata: *c_meta,
                        ..SpEvent::default()
                    };
                    self.apply_raw(&raw);
                });
            }
            Event::PingSampled {
                rtt_ms,
                sequence,
                total,
            } => {
                let raw = SpEvent {
                    kind: SP_EVENT_PING_SAMPLED,
                    has_rtt: u8::from(rtt_ms.is_some()),
                    rtt_ms: rtt_ms.unwrap_or(0.0),
                    ping_seq: *sequence,
                    ping_total: *total,
                    ..SpEvent::default()
                };
                self.apply_raw(&raw);
            }
            Event::LoadedLatency { phase, rtt_ms } => {
                let raw = SpEvent {
                    kind: SP_EVENT_LOADED_LATENCY,
                    phase: phase.to_raw(),
                    has_rtt: 1,
                    rtt_ms: *rtt_ms,
                    ..SpEvent::default()
                };
                self.apply_raw(&raw);
            }
            Event::DownloadProgressed { sample, progress } => {
                let raw = SpEvent {
                    kind: SP_EVENT_DOWNLOAD_PROGRESSED,
                    sample: (*sample).into(),
                    progress: *progress,
                    ..SpEvent::default()
                };
                self.apply_raw(&raw);
            }
            Event::UploadProgressed { sample, progress } => {
                let raw = SpEvent {
                    kind: SP_EVENT_UPLOAD_PROGRESSED,
                    sample: (*sample).into(),
                    progress: *progress,
                    ..SpEvent::default()
                };
                self.apply_raw(&raw);
            }
            Event::Finished => {
                let raw = SpEvent {
                    kind: SP_EVENT_FINISHED,
                    phase: SP_PHASE_COMPLETE,
                    ..SpEvent::default()
                };
                self.apply_raw(&raw);
            }
            Event::Failed(err) => {
                let msg = cstring_lossy(&err.message);
                let raw = SpEvent {
                    kind: SP_EVENT_FAILED,
                    phase: SP_PHASE_FAILED,
                    error_kind: err.kind.to_raw(),
                    error_message: msg.as_ptr(),
                    ..SpEvent::default()
                };
                self.apply_raw(&raw);
            }
            Event::Cancelled => {
                let raw = SpEvent {
                    kind: SP_EVENT_CANCELLED,
                    phase: SP_PHASE_CANCELLED,
                    ..SpEvent::default()
                };
                self.apply_raw(&raw);
            }
        }
    }

    fn apply_raw(&mut self, raw: &SpEvent) {
        // SAFETY: `self.ptr` and `raw` are valid for the duration of the call.
        unsafe { sys::sp_model_apply_event(self.ptr.as_ptr(), raw) };
    }

    /// Captures an owned [`ModelSnapshot`] from the current C++ model state.
    #[must_use]
    pub fn snapshot(&self) -> ModelSnapshot {
        let mut raw = SpSnapshot::default();
        // SAFETY: `self.ptr` is valid and `raw` is exclusively borrowed.
        unsafe { sys::sp_model_snapshot(self.ptr.as_ptr(), &raw mut raw) };
        // SAFETY: All pointers in `raw` remain valid until the next mutation of `self.ptr`,
        // and we copy everything into owned Rust values before returning.
        unsafe {
            let ping_samples_ms = copy_slice(raw.ping_samples_ms, raw.ping_samples_len);
            let download_samples = copy_slice(raw.download_samples, raw.download_samples_len)
                .into_iter()
                .map(Into::into)
                .collect();
            let upload_samples = copy_slice(raw.upload_samples, raw.upload_samples_len)
                .into_iter()
                .map(Into::into)
                .collect();
            ModelSnapshot {
                phase: Phase::from_raw(raw.phase),
                run_id: raw.run_id,
                stream_count: raw.stream_count,
                phase_duration_s: raw.phase_duration_s,
                endpoint: cstr_owned(raw.endpoint),
                metadata: Metadata::from_raw(&raw.metadata),
                pings_sent: raw.pings_sent,
                pings_total: raw.pings_total,
                ping_samples_ms,
                latency: (raw.has_latency != 0).then_some(raw.latency.into()),
                download_loaded_latency: (raw.has_dl_loaded_latency != 0)
                    .then_some(raw.dl_loaded_latency.into()),
                upload_loaded_latency: (raw.has_ul_loaded_latency != 0)
                    .then_some(raw.ul_loaded_latency.into()),
                download_progress: raw.download_progress,
                download_current_mbps: raw.download_current_mbps,
                download_bytes: raw.download_bytes,
                download_elapsed_s: raw.download_elapsed_s,
                download_samples,
                download: (raw.has_download != 0).then_some(raw.download.into()),
                upload_progress: raw.upload_progress,
                upload_current_mbps: raw.upload_current_mbps,
                upload_bytes: raw.upload_bytes,
                upload_elapsed_s: raw.upload_elapsed_s,
                upload_samples,
                upload: (raw.has_upload != 0).then_some(raw.upload.into()),
                error: (raw.has_error != 0).then(|| SpeedTestError {
                    kind: ErrorKind::from_raw(raw.error_kind),
                    message: cstr_owned(raw.error_message),
                }),
            }
        }
    }

    /// Formats the current test result as JSON using the C++ core serializer.
    #[must_use]
    pub fn to_json(&self) -> String {
        read_formatted(|buf, cap| {
            // SAFETY: `self.ptr` is valid and `buf` has capacity `cap`.
            unsafe { sys::sp_model_format_json(self.ptr.as_ptr(), buf, cap) }
        })
    }
}

impl Drop for Model {
    fn drop(&mut self) {
        // SAFETY: `self.ptr` was allocated by `sp_model_create` and is dropped exactly once.
        unsafe { sys::sp_model_destroy(self.ptr.as_ptr()) };
    }
}

/// Thread-safe handle for executing and cancelling a speed test via `libcurl`.
pub struct Runner {
    ptr: NonNull<SpRunner>,
}

// SAFETY: `SpRunner` synchronizes stop-source access with an internal mutex and atomic flag.
unsafe impl Send for Runner {}
// SAFETY: `cancel(&self)` is thread-safe, and `run(&self, ...)` uses a fresh stop source per run.
unsafe impl Sync for Runner {}

impl Runner {
    /// Creates a new speed test runner.
    ///
    /// # Errors
    /// Returns an error if allocation fails.
    pub fn new() -> Result<Self, SpeedTestError> {
        // SAFETY: `sp_runner_create` takes no preconditions and initializes libcurl once.
        let raw = unsafe { sys::sp_runner_create() };
        let ptr = NonNull::new(raw).ok_or_else(|| SpeedTestError {
            kind: ErrorKind::Internal,
            message: "failed to allocate speedtest runner".to_owned(),
        })?;
        Ok(Self { ptr })
    }

    /// Signals the currently active speed test run (if any) to cancel cleanly.
    pub fn cancel(&self) {
        // SAFETY: `self.ptr` is valid and `sp_runner_cancel` is thread-safe.
        unsafe { sys::sp_runner_cancel(self.ptr.as_ptr()) };
    }

    /// Runs a blocking speed test, invoking `on_event` for each state transition or sample.
    ///
    /// Returns [`RunOutcome::Completed`] when finished, [`RunOutcome::Cancelled`] when cancelled,
    /// or the underlying [`SpeedTestError`] reported by the runner.
    ///
    /// # Errors
    /// Returns an error if `config.endpoint` is invalid, the runner is busy, or the network test fails.
    pub fn run<F: FnMut(Event)>(
        &self,
        config: &Config,
        mut on_event: F,
    ) -> Result<RunOutcome, SpeedTestError> {
        struct TrampolineState<'a, F> {
            callback: &'a mut F,
            last_error: Option<SpeedTestError>,
        }

        unsafe extern "C" fn trampoline<F: FnMut(Event)>(
            event: *const SpEvent,
            userdata: *mut c_void,
        ) {
            if event.is_null() || userdata.is_null() {
                return;
            }
            // Never let a Rust panic unwind across the C ABI boundary.
            let _ = catch_unwind(AssertUnwindSafe(|| {
                // SAFETY: `event` and `userdata` are valid for the synchronous callback invocation.
                let state = unsafe { &mut *(userdata.cast::<TrampolineState<'_, F>>()) };
                let raw = unsafe { &*event };
                if let Some(ev) = Event::from_raw(raw) {
                    if let Event::Failed(ref err) = ev {
                        state.last_error = Some(err.clone());
                    }
                    (state.callback)(ev);
                }
            }));
        }

        let mut last_error = None;
        let rc = config.with_c_config(|raw_cfg| {
            let mut state = TrampolineState {
                callback: &mut on_event,
                last_error: None,
            };
            let userdata = (&raw mut state).cast::<c_void>();
            // SAFETY: `self.ptr`, `raw_cfg`, and `userdata` remain valid for the entire blocking call.
            let status = unsafe {
                sys::sp_runner_run(self.ptr.as_ptr(), raw_cfg, Some(trampoline::<F>), userdata)
            };
            last_error = state.last_error;
            status
        })?;

        match rc {
            SP_RUN_COMPLETED => Ok(RunOutcome::Completed),
            SP_RUN_CANCELLED => Ok(RunOutcome::Cancelled),
            SP_RUN_BUSY => Err(last_error.unwrap_or_else(|| SpeedTestError {
                kind: ErrorKind::InvalidArgument,
                message: "speedtest runner is already executing".to_owned(),
            })),
            SP_RUN_ERROR => Err(last_error.unwrap_or_else(|| SpeedTestError {
                kind: ErrorKind::Network,
                message: "speed test failed".to_owned(),
            })),
            _ => Err(last_error.unwrap_or_else(|| SpeedTestError {
                kind: ErrorKind::Internal,
                message: format!("unexpected runner status: {rc}"),
            })),
        }
    }
}

impl Drop for Runner {
    fn drop(&mut self) {
        // SAFETY: `self.ptr` was allocated by `sp_runner_create` and is dropped exactly once.
        unsafe { sys::sp_runner_destroy(self.ptr.as_ptr()) };
    }
}

/// Returns the core library version string.
#[must_use]
pub fn version() -> &'static str {
    // SAFETY: `sp_version` returns a valid pointer to a static UTF-8 C literal.
    unsafe { cstr_static(sys::sp_version()) }
}

/// Returns the default Cloudflare speed test endpoint URL.
#[must_use]
pub fn default_endpoint() -> &'static str {
    // SAFETY: `sp_default_endpoint` returns a valid pointer to a static UTF-8 C literal.
    unsafe { cstr_static(sys::sp_default_endpoint()) }
}

/// Validates and normalizes an endpoint URL using the C++ parser.
///
/// # Errors
/// Returns an error describing why the URL was rejected.
pub fn validate_endpoint(raw_url: &str) -> Result<String, SpeedTestError> {
    let c_url = CString::new(raw_url).map_err(|_| SpeedTestError {
        kind: ErrorKind::InvalidArgument,
        message: "endpoint URL must not contain NUL bytes".to_owned(),
    })?;
    let mut out = vec![0u8; URL_BUF_CAP];
    let mut err = vec![0u8; ERROR_BUF_CAP];
    // SAFETY: all pointers and buffer capacities are valid for the call.
    let rc = unsafe {
        sys::sp_validate_endpoint(
            c_url.as_ptr(),
            out.as_mut_ptr().cast::<c_char>(),
            out.len(),
            err.as_mut_ptr().cast::<c_char>(),
            err.len(),
        )
    };
    if rc == 0 {
        // SAFETY: C side guarantees NUL termination within `out.len()`.
        Ok(unsafe { cstr_owned(out.as_ptr().cast::<c_char>()) })
    } else {
        // SAFETY: C side guarantees NUL termination within `err.len()`.
        let message = unsafe { cstr_owned(err.as_ptr().cast::<c_char>()) };
        Err(SpeedTestError {
            kind: ErrorKind::InvalidArgument,
            message,
        })
    }
}

/// Formats throughput (Mbps) into a human-readable string (`Kbps`, `Mbps`, `Gbps`).
#[must_use]
pub fn format_speed(mbps: f64) -> String {
    read_formatted_fixed(|buf, cap| {
        // SAFETY: `buf` is writable for `cap` bytes.
        unsafe { sys::sp_format_speed(mbps, buf, cap) }
    })
}

/// Formats a compact throughput axis label (`500K`, `2.5`, `100`, `1G`).
#[must_use]
pub fn format_axis_speed(mbps: f64) -> String {
    read_formatted_fixed(|buf, cap| {
        // SAFETY: `buf` is writable for `cap` bytes.
        unsafe { sys::sp_format_axis_speed(mbps, buf, cap) }
    })
}

/// Formats a compact latency axis label in milliseconds.
#[must_use]
pub fn format_axis_ms(millis: f64) -> String {
    read_formatted_fixed(|buf, cap| {
        // SAFETY: `buf` is writable for `cap` bytes.
        unsafe { sys::sp_format_axis_ms(millis, buf, cap) }
    })
}

/// Formats a byte count using binary IEC units (`B`, `KiB`, `MiB`, `GiB`).
#[must_use]
pub fn format_bytes(bytes: u64) -> String {
    read_formatted_fixed(|buf, cap| {
        // SAFETY: `buf` is writable for `cap` bytes.
        unsafe { sys::sp_format_bytes(bytes, buf, cap) }
    })
}

/// Formats server location metadata into a single display string.
#[must_use]
pub fn format_location(meta: &Metadata) -> String {
    meta.with_c_metadata(|c_meta| {
        read_formatted_fixed(|buf, cap| {
            // SAFETY: `c_meta` and `buf` are valid for the call.
            unsafe { sys::sp_format_location(c_meta, buf, cap) }
        })
    })
}

/// Computes a clean rounded chart axis ceiling >= `value`.
#[must_use]
pub fn nice_axis_max(value: f64) -> f64 {
    // SAFETY: pure numeric function with no pointer arguments.
    unsafe { sys::sp_nice_axis_max(value) }
}

/// Computes the speedometer dial scale ceiling for the given peak throughput.
#[must_use]
pub fn dial_ceiling_mbps(peak_mbps: f64) -> f64 {
    // SAFETY: pure numeric function with no pointer arguments.
    unsafe { sys::sp_dial_ceiling_mbps(peak_mbps) }
}

/// Maps `mbps` onto `[0.0, 1.0]` using the core library's logarithmic gauge curve.
#[must_use]
pub fn speed_gauge_ratio(mbps: f64, ceiling_mbps: f64) -> f64 {
    // SAFETY: pure numeric function with no pointer arguments.
    unsafe { sys::sp_speed_gauge_ratio(mbps, ceiling_mbps) }
}

/// Computes a connection quality grade (`A+` through `D`) once latency and download are available.
#[must_use]
pub fn compute_quality_rating(
    latency: Option<&LatencyStats>,
    download: Option<&TransferStats>,
    upload: Option<&TransferStats>,
) -> Option<QualityRating> {
    let c_lat = latency.copied().map(SpLatencyStats::from);
    let c_dl = download.copied().map(SpTransferStats::from);
    let c_ul = upload.copied().map(SpTransferStats::from);
    let mut out = SpQualityRating::default();
    // SAFETY: all non-null pointers refer to valid stack structs for the call.
    let ok = unsafe {
        sys::sp_compute_quality_rating(
            c_lat.as_ref().map_or(std::ptr::null(), std::ptr::from_ref),
            c_dl.as_ref().map_or(std::ptr::null(), std::ptr::from_ref),
            c_ul.as_ref().map_or(std::ptr::null(), std::ptr::from_ref),
            &raw mut out,
        )
    };
    if ok != 0 && out.valid != 0 {
        // SAFETY: `grade` and `label` point to static UTF-8 string literals in C++.
        unsafe {
            Some(QualityRating {
                grade: cstr_static(out.grade),
                label: cstr_static(out.label),
            })
        }
    } else {
        None
    }
}

/// Computes a bufferbloat grade (`A+` through `F`) from unloaded vs. loaded latency stats.
#[must_use]
pub fn compute_bufferbloat_rating(
    unloaded: Option<&LatencyStats>,
    download_loaded: Option<&LatencyStats>,
    upload_loaded: Option<&LatencyStats>,
) -> Option<BufferbloatRating> {
    let c_base = unloaded.copied().map(SpLatencyStats::from);
    let c_dl = download_loaded.copied().map(SpLatencyStats::from);
    let c_ul = upload_loaded.copied().map(SpLatencyStats::from);
    let mut out = SpBufferbloatRating::default();
    // SAFETY: all non-null pointers refer to valid stack structs for the call.
    let ok = unsafe {
        sys::sp_compute_bufferbloat_rating(
            c_base.as_ref().map_or(std::ptr::null(), std::ptr::from_ref),
            c_dl.as_ref().map_or(std::ptr::null(), std::ptr::from_ref),
            c_ul.as_ref().map_or(std::ptr::null(), std::ptr::from_ref),
            &raw mut out,
        )
    };
    if ok != 0 && out.valid != 0 {
        // SAFETY: `grade` and `label` point to static UTF-8 string literals in C++.
        unsafe {
            Some(BufferbloatRating {
                grade: cstr_static(out.grade),
                label: cstr_static(out.label),
                delta_ms: out.delta_ms,
            })
        }
    } else {
        None
    }
}

/// Computes a histogram with `bins` buckets over `[min_val, max_val]`.
#[must_use]
pub fn compute_histogram(values: &[f64], bins: usize, min_val: f64, max_val: f64) -> Vec<usize> {
    if bins == 0 {
        return Vec::new();
    }
    let mut counts = vec![0usize; bins];
    let values_ptr = if values.is_empty() {
        std::ptr::null()
    } else {
        values.as_ptr()
    };
    // SAFETY: `values_ptr` is valid for `values.len()` elements and `counts` has length `bins`.
    unsafe {
        sys::sp_compute_histogram(
            values_ptr,
            values.len(),
            bins,
            min_val,
            max_val,
            counts.as_mut_ptr(),
        );
    }
    counts
}

fn cstring_lossy(value: &str) -> CString {
    CString::new(value).unwrap_or_else(|_| {
        let sanitized: Vec<u8> = value.bytes().filter(|&b| b != 0).collect();
        CString::new(sanitized).expect("NUL bytes already stripped")
    })
}

unsafe fn cstr_static(ptr: *const c_char) -> &'static str {
    if ptr.is_null() {
        return "";
    }
    // SAFETY: caller guarantees `ptr` points to a static NUL-terminated UTF-8 string.
    unsafe { CStr::from_ptr(ptr) }.to_str().unwrap_or("")
}

unsafe fn cstr_owned(ptr: *const c_char) -> String {
    if ptr.is_null() {
        return String::new();
    }
    // SAFETY: caller guarantees `ptr` points to a valid NUL-terminated C string.
    unsafe { CStr::from_ptr(ptr) }
        .to_string_lossy()
        .into_owned()
}

unsafe fn copy_slice<T: Copy>(ptr: *const T, len: usize) -> Vec<T> {
    if ptr.is_null() || len == 0 {
        return Vec::new();
    }
    // SAFETY: caller guarantees `ptr` is valid for `len` initialized elements.
    unsafe { std::slice::from_raw_parts(ptr, len) }.to_vec()
}

fn read_formatted_fixed(f: impl FnOnce(*mut c_char, usize) -> usize) -> String {
    let mut buf = [0u8; FORMAT_BUF_CAP];
    let needed = f(buf.as_mut_ptr().cast::<c_char>(), buf.len());
    let len = needed.min(buf.len() - 1);
    String::from_utf8_lossy(&buf[..len]).into_owned()
}

fn read_formatted(mut f: impl FnMut(*mut c_char, usize) -> usize) -> String {
    let mut buf = vec![0u8; FORMAT_BUF_CAP];
    let needed = f(buf.as_mut_ptr().cast::<c_char>(), buf.len());
    if needed >= buf.len() {
        buf.resize(needed + 1, 0);
        let _ = f(buf.as_mut_ptr().cast::<c_char>(), buf.len());
    }
    let len = needed.min(buf.len().saturating_sub(1));
    String::from_utf8_lossy(&buf[..len]).into_owned()
}

const _: () = {
    const fn assert_send<T: Send>() {}
    const fn assert_send_sync<T: Send + Sync>() {}
    assert_send::<Model>();
    assert_send_sync::<Runner>();
};

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn core_helpers_round_trip_through_cpp() {
        assert_eq!(version(), "0.1.0");
        assert_eq!(default_endpoint(), "https://speed.cloudflare.com");
        assert_eq!(Phase::Download.label(), "Testing download");
        assert_eq!(format_speed(1250.0), "1.25 Gbps");
        assert_eq!(format_bytes(2048), "2.0 KiB");
        assert_eq!(format_axis_speed(1000.0), "1G");
        assert_eq!(format_axis_ms(2.5), "2.5");
        assert!((nice_axis_max(24.75) - 25.0).abs() < 1e-9);
        assert!((dial_ceiling_mbps(1500.0) - 2500.0).abs() < 1e-9);
        assert!(speed_gauge_ratio(10.0, 1000.0) < speed_gauge_ratio(500.0, 1000.0));
        assert_eq!(
            validate_endpoint("https://example.com//").expect("valid URL"),
            "https://example.com"
        );
        assert!(validate_endpoint("ftp://example.com").is_err());
        assert_eq!(
            compute_histogram(&[10.0, 11.0, 19.0, 20.0], 4, 10.0, 20.0),
            vec![2, 0, 0, 2]
        );
    }

    #[test]
    fn model_drives_cpp_elm_state_machine() {
        let cfg = Config::quick("https://speed.cloudflare.com".to_owned());
        let mut model = Model::new(&cfg).expect("model creation");
        assert_eq!(model.snapshot().phase, Phase::Idle);

        model.apply(&Event::PhaseChanged(Phase::Ping));
        model.apply(&Event::MetadataReceived(Metadata {
            ip: "203.0.113.10".to_owned(),
            isp: "ExampleNet".to_owned(),
            city: "Mumbai".to_owned(),
            region: "MH".to_owned(),
            country: "IN".to_owned(),
            colo: "BOM".to_owned(),
            ..Metadata::default()
        }));
        model.apply(&Event::PingSampled {
            rtt_ms: Some(12.0),
            sequence: 1,
            total: 5,
        });
        model.apply(&Event::DownloadProgressed {
            sample: TransferSample {
                elapsed_s: 1.0,
                bytes: 25_000_000,
                mbps: 200.0,
            },
            progress: 0.5,
        });
        model.apply(&Event::UploadProgressed {
            sample: TransferSample {
                elapsed_s: 1.0,
                bytes: 12_500_000,
                mbps: 100.0,
            },
            progress: 0.5,
        });
        model.apply(&Event::Finished);

        let snap = model.snapshot();
        assert_eq!(snap.phase, Phase::Complete);
        assert_eq!(snap.metadata.colo, "BOM");
        assert_eq!(snap.latency.expect("latency stats").received, 1);
        assert_eq!(snap.download_samples.len(), 1);
        assert_eq!(snap.upload_samples.len(), 1);

        let rating = compute_quality_rating(
            snap.latency.as_ref(),
            snap.download.as_ref(),
            snap.upload.as_ref(),
        )
        .expect("quality rating");
        assert_eq!(rating.grade, "A+");

        let json = model.to_json();
        assert!(json.contains("\"colo\": \"BOM\""), "json: {json}");
    }

    #[test]
    fn validated_newtypes_and_builder_enforce_bounds() {
        assert!(PingCount::try_new(0).is_err());
        assert!(PingCount::try_new(MAX_PINGS + 1).is_err());
        assert_eq!(PingCount::try_new(10).expect("valid").get(), 10);

        assert!(StreamCount::try_new(0).is_err());
        assert!(StreamCount::try_new(MAX_STREAMS + 1).is_err());
        assert_eq!(StreamCount::try_new(4).expect("valid").get(), 4);

        assert!(PhaseDuration::try_from_secs(0).is_err());
        assert!(PhaseDuration::try_from_secs(MAX_DURATION_S + 1).is_err());
        assert_eq!(PhaseDuration::try_from_secs(8).expect("valid").as_secs(), 8);

        assert!(EndpointUrl::try_new("ftp://example.com").is_err());
        assert_eq!(
            EndpointUrl::try_new("https://example.com//")
                .expect("valid")
                .as_str(),
            "https://example.com"
        );

        let cfg = Config::builder()
            .endpoint("https://example.com/")
            .ping_count(12)
            .stream_count(3)
            .phase_duration_secs(6)
            .build()
            .expect("valid config");
        assert_eq!(cfg.endpoint, "https://example.com");
        assert_eq!(cfg.ping_count, 12);
        assert_eq!(cfg.stream_count, 3);
        assert_eq!(cfg.phase_duration.as_secs(), 6);
    }

    #[cfg(feature = "serde")]
    #[test]
    fn serde_round_trip_and_validation() {
        let count = PingCount::try_new(7).expect("valid");
        let encoded = serde_json::to_string(&count).expect("serialize");
        let decoded: PingCount = serde_json::from_str(&encoded).expect("deserialize");
        assert_eq!(decoded, count);
        assert!(serde_json::from_str::<PingCount>("999").is_err());

        let url = EndpointUrl::try_new("https://speed.cloudflare.com").expect("valid");
        let url_json = serde_json::to_string(&url).expect("serialize");
        let url_back: EndpointUrl = serde_json::from_str(&url_json).expect("deserialize");
        assert_eq!(url_back, url);
        assert!(serde_json::from_str::<EndpointUrl>("\"ftp://bad\"").is_err());
    }
}
