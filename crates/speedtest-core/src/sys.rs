//! Raw C ABI declarations matching `src/ffi/speedtest_c.h`.

use std::ffi::{c_char, c_double, c_int, c_void};

pub const SP_PHASE_IDLE: u8 = 0;
pub const SP_PHASE_METADATA: u8 = 1;
pub const SP_PHASE_PING: u8 = 2;
pub const SP_PHASE_DOWNLOAD: u8 = 3;
pub const SP_PHASE_UPLOAD: u8 = 4;
pub const SP_PHASE_COMPLETE: u8 = 5;
pub const SP_PHASE_FAILED: u8 = 6;
pub const SP_PHASE_CANCELLED: u8 = 7;

pub const SP_ERROR_INVALID_ARGUMENT: u8 = 0;
pub const SP_ERROR_NETWORK: u8 = 1;
pub const SP_ERROR_TERMINAL: u8 = 2;
pub const SP_ERROR_CANCELLED: u8 = 3;
pub const SP_ERROR_INTERNAL: u8 = 4;

pub const SP_EVENT_PHASE_CHANGED: u8 = 0;
pub const SP_EVENT_METADATA_RECEIVED: u8 = 1;
pub const SP_EVENT_PING_SAMPLED: u8 = 2;
pub const SP_EVENT_DOWNLOAD_PROGRESSED: u8 = 3;
pub const SP_EVENT_UPLOAD_PROGRESSED: u8 = 4;
pub const SP_EVENT_FINISHED: u8 = 5;
pub const SP_EVENT_FAILED: u8 = 6;
pub const SP_EVENT_CANCELLED: u8 = 7;
pub const SP_EVENT_LOADED_LATENCY: u8 = 8;

pub const SP_RUN_COMPLETED: c_int = 0;
pub const SP_RUN_CANCELLED: c_int = 1;
pub const SP_RUN_ERROR: c_int = -1;
pub const SP_RUN_BUSY: c_int = -2;

pub const SP_IP_AUTO: u8 = 0;
pub const SP_IP_V4: u8 = 1;
pub const SP_IP_V6: u8 = 2;

pub const SP_BACKEND_CLOUDFLARE: u8 = 0;
pub const SP_BACKEND_LIBRESPEED: u8 = 1;
pub const SP_BACKEND_GENERIC: u8 = 2;

#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct SpConfig {
    pub endpoint: *const c_char,
    pub ping_count: usize,
    pub stream_count: usize,
    pub phase_duration_s: u64,
    pub connect_timeout_s: usize,
    pub ip_version: u8,
    pub backend: u8,
    pub skip_latency: u8,
    pub skip_download: u8,
    pub skip_upload: u8,
    pub _pad: [u8; 3],
    pub proxy: *const c_char,
    pub interface_name: *const c_char,
    pub headers: *const *const c_char,
    pub headers_len: usize,
}

#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct SpMetadata {
    pub ip: *const c_char,
    pub isp: *const c_char,
    pub city: *const c_char,
    pub region: *const c_char,
    pub country: *const c_char,
    pub colo: *const c_char,
    pub server_ip: *const c_char,
    pub http_version: *const c_char,
    pub dns_ms: c_double,
    pub tcp_connect_ms: c_double,
    pub tls_handshake_ms: c_double,
}

impl Default for SpMetadata {
    fn default() -> Self {
        Self {
            ip: std::ptr::null(),
            isp: std::ptr::null(),
            city: std::ptr::null(),
            region: std::ptr::null(),
            country: std::ptr::null(),
            colo: std::ptr::null(),
            server_ip: std::ptr::null(),
            http_version: std::ptr::null(),
            dns_ms: 0.0,
            tcp_connect_ms: 0.0,
            tls_handshake_ms: 0.0,
        }
    }
}

#[repr(C)]
#[derive(Debug, Clone, Copy, Default)]
pub struct SpTransferSample {
    pub elapsed_s: c_double,
    pub bytes: u64,
    pub mbps: c_double,
}

#[repr(C)]
#[derive(Debug, Clone, Copy, Default)]
pub struct SpLatencyStats {
    pub min_ms: c_double,
    pub avg_ms: c_double,
    pub median_ms: c_double,
    pub p95_ms: c_double,
    pub max_ms: c_double,
    pub jitter_ms: c_double,
    pub sent: usize,
    pub received: usize,
    pub packet_loss_pct: c_double,
}

#[repr(C)]
#[derive(Debug, Clone, Copy, Default)]
pub struct SpTransferStats {
    pub mbps: c_double,
    pub peak_mbps: c_double,
    pub bytes: u64,
    pub elapsed_s: c_double,
}

#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct SpQualityRating {
    pub grade: *const c_char,
    pub label: *const c_char,
    pub valid: u8,
}

impl Default for SpQualityRating {
    fn default() -> Self {
        Self {
            grade: std::ptr::null(),
            label: std::ptr::null(),
            valid: 0,
        }
    }
}

#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct SpBufferbloatRating {
    pub grade: *const c_char,
    pub label: *const c_char,
    pub delta_ms: c_double,
    pub valid: u8,
}

impl Default for SpBufferbloatRating {
    fn default() -> Self {
        Self {
            grade: std::ptr::null(),
            label: std::ptr::null(),
            delta_ms: 0.0,
            valid: 0,
        }
    }
}

#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct SpEvent {
    pub kind: u8,
    pub phase: u8,
    pub has_rtt: u8,
    pub error_kind: u8,
    pub metadata: SpMetadata,
    pub rtt_ms: c_double,
    pub ping_seq: usize,
    pub ping_total: usize,
    pub sample: SpTransferSample,
    pub progress: c_double,
    pub error_message: *const c_char,
}

impl Default for SpEvent {
    fn default() -> Self {
        Self {
            kind: SP_EVENT_PHASE_CHANGED,
            phase: SP_PHASE_IDLE,
            has_rtt: 0,
            error_kind: SP_ERROR_INTERNAL,
            metadata: SpMetadata::default(),
            rtt_ms: 0.0,
            ping_seq: 0,
            ping_total: 0,
            sample: SpTransferSample::default(),
            progress: 0.0,
            error_message: std::ptr::null(),
        }
    }
}

#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct SpSnapshot {
    pub phase: u8,
    pub has_latency: u8,
    pub has_dl_loaded_latency: u8,
    pub has_ul_loaded_latency: u8,
    pub has_download: u8,
    pub has_upload: u8,
    pub has_error: u8,
    pub error_kind: u8,
    pub run_id: usize,
    pub stream_count: usize,
    pub phase_duration_s: u64,
    pub endpoint: *const c_char,
    pub metadata: SpMetadata,
    pub pings_sent: usize,
    pub pings_total: usize,
    pub ping_samples_ms: *const c_double,
    pub ping_samples_len: usize,
    pub latency: SpLatencyStats,
    pub dl_loaded_latency: SpLatencyStats,
    pub ul_loaded_latency: SpLatencyStats,
    pub download_progress: c_double,
    pub download_current_mbps: c_double,
    pub download_bytes: u64,
    pub download_elapsed_s: c_double,
    pub download_samples: *const SpTransferSample,
    pub download_samples_len: usize,
    pub download: SpTransferStats,
    pub upload_progress: c_double,
    pub upload_current_mbps: c_double,
    pub upload_bytes: u64,
    pub upload_elapsed_s: c_double,
    pub upload_samples: *const SpTransferSample,
    pub upload_samples_len: usize,
    pub upload: SpTransferStats,
    pub error_message: *const c_char,
}

impl Default for SpSnapshot {
    fn default() -> Self {
        Self {
            phase: SP_PHASE_IDLE,
            has_latency: 0,
            has_dl_loaded_latency: 0,
            has_ul_loaded_latency: 0,
            has_download: 0,
            has_upload: 0,
            has_error: 0,
            error_kind: SP_ERROR_INTERNAL,
            run_id: 0,
            stream_count: 0,
            phase_duration_s: 0,
            endpoint: std::ptr::null(),
            metadata: SpMetadata::default(),
            pings_sent: 0,
            pings_total: 0,
            ping_samples_ms: std::ptr::null(),
            ping_samples_len: 0,
            latency: SpLatencyStats::default(),
            dl_loaded_latency: SpLatencyStats::default(),
            ul_loaded_latency: SpLatencyStats::default(),
            download_progress: 0.0,
            download_current_mbps: 0.0,
            download_bytes: 0,
            download_elapsed_s: 0.0,
            download_samples: std::ptr::null(),
            download_samples_len: 0,
            download: SpTransferStats::default(),
            upload_progress: 0.0,
            upload_current_mbps: 0.0,
            upload_bytes: 0,
            upload_elapsed_s: 0.0,
            upload_samples: std::ptr::null(),
            upload_samples_len: 0,
            upload: SpTransferStats::default(),
            error_message: std::ptr::null(),
        }
    }
}

#[repr(C)]
pub struct SpModel {
    _private: [u8; 0],
}

#[repr(C)]
pub struct SpRunner {
    _private: [u8; 0],
}

pub type SpEventCallback =
    Option<unsafe extern "C" fn(event: *const SpEvent, userdata: *mut c_void)>;

unsafe extern "C" {
    pub fn sp_version() -> *const c_char;
    pub fn sp_default_endpoint() -> *const c_char;
    pub fn sp_phase_label(phase: u8) -> *const c_char;

    pub fn sp_validate_endpoint(
        raw_url: *const c_char,
        out_buf: *mut c_char,
        out_cap: usize,
        err_buf: *mut c_char,
        err_cap: usize,
    ) -> c_int;

    pub fn sp_format_speed(mbps: c_double, out_buf: *mut c_char, out_cap: usize) -> usize;
    pub fn sp_format_axis_speed(mbps: c_double, out_buf: *mut c_char, out_cap: usize) -> usize;
    pub fn sp_format_axis_ms(millis: c_double, out_buf: *mut c_char, out_cap: usize) -> usize;
    pub fn sp_format_bytes(bytes: u64, out_buf: *mut c_char, out_cap: usize) -> usize;
    pub fn sp_format_location(
        meta: *const SpMetadata,
        out_buf: *mut c_char,
        out_cap: usize,
    ) -> usize;

    pub fn sp_nice_axis_max(value: c_double) -> c_double;
    pub fn sp_dial_ceiling_mbps(peak_mbps: c_double) -> c_double;
    pub fn sp_speed_gauge_ratio(mbps: c_double, ceiling_mbps: c_double) -> c_double;

    pub fn sp_compute_quality_rating(
        latency: *const SpLatencyStats,
        download: *const SpTransferStats,
        upload: *const SpTransferStats,
        out_rating: *mut SpQualityRating,
    ) -> c_int;

    pub fn sp_compute_bufferbloat_rating(
        unloaded: *const SpLatencyStats,
        download_loaded: *const SpLatencyStats,
        upload_loaded: *const SpLatencyStats,
        out_rating: *mut SpBufferbloatRating,
    ) -> c_int;

    pub fn sp_compute_histogram(
        values: *const c_double,
        count: usize,
        bins: usize,
        min_val: c_double,
        max_val: c_double,
        out_counts: *mut usize,
    );

    pub fn sp_model_create(cfg: *const SpConfig) -> *mut SpModel;
    pub fn sp_model_destroy(model: *mut SpModel);
    pub fn sp_model_reset(model: *mut SpModel, cfg: *const SpConfig);
    pub fn sp_model_apply_event(model: *mut SpModel, event: *const SpEvent);
    pub fn sp_model_snapshot(model: *const SpModel, out_snapshot: *mut SpSnapshot);
    pub fn sp_model_format_json(
        model: *const SpModel,
        out_buf: *mut c_char,
        out_cap: usize,
    ) -> usize;

    pub fn sp_runner_create() -> *mut SpRunner;
    pub fn sp_runner_destroy(runner: *mut SpRunner);
    pub fn sp_runner_cancel(runner: *mut SpRunner);
    pub fn sp_runner_run(
        runner: *mut SpRunner,
        cfg: *const SpConfig,
        cb: SpEventCallback,
        userdata: *mut c_void,
    ) -> c_int;
}
