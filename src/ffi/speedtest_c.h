#ifndef SPEEDTEST_C_H
#define SPEEDTEST_C_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum SpPhase {
    SP_PHASE_IDLE = 0,
    SP_PHASE_METADATA = 1,
    SP_PHASE_PING = 2,
    SP_PHASE_DOWNLOAD = 3,
    SP_PHASE_UPLOAD = 4,
    SP_PHASE_COMPLETE = 5,
    SP_PHASE_FAILED = 6,
    SP_PHASE_CANCELLED = 7
} SpPhase;

typedef enum SpErrorKind {
    SP_ERROR_INVALID_ARGUMENT = 0,
    SP_ERROR_NETWORK = 1,
    SP_ERROR_TERMINAL = 2,
    SP_ERROR_CANCELLED = 3,
    SP_ERROR_INTERNAL = 4
} SpErrorKind;

typedef enum SpEventKind {
    SP_EVENT_PHASE_CHANGED = 0,
    SP_EVENT_METADATA_RECEIVED = 1,
    SP_EVENT_PING_SAMPLED = 2,
    SP_EVENT_DOWNLOAD_PROGRESSED = 3,
    SP_EVENT_UPLOAD_PROGRESSED = 4,
    SP_EVENT_FINISHED = 5,
    SP_EVENT_FAILED = 6,
    SP_EVENT_CANCELLED = 7,
    SP_EVENT_LOADED_LATENCY = 8
} SpEventKind;

typedef enum SpIpVersion {
    SP_IP_AUTO = 0,
    SP_IP_V4 = 1,
    SP_IP_V6 = 2
} SpIpVersion;

typedef enum SpBackendKind {
    SP_BACKEND_CLOUDFLARE = 0,
    SP_BACKEND_LIBRESPEED = 1,
    SP_BACKEND_GENERIC = 2
} SpBackendKind;

/* All string fields are borrowed for the duration of the call/callback. */
typedef struct SpConfig {
    const char* endpoint;       /* NULL or empty uses default endpoint. */
    size_t ping_count;          /* 0 uses default. */
    size_t stream_count;        /* 0 uses default. */
    uint64_t phase_duration_s;  /* 0 uses default. */
    size_t connect_timeout_s;   /* 0 uses default. */
    uint8_t ip_version;         /* SpIpVersion value. */
    uint8_t backend;            /* SpBackendKind value. */
    uint8_t skip_latency;       /* Non-zero skips latency phase. */
    uint8_t skip_download;      /* Non-zero skips download phase. */
    uint8_t skip_upload;        /* Non-zero skips upload phase. */
    uint8_t _pad[3];
    const char* proxy;          /* NULL or empty disables explicit proxy. */
    const char* interface_name; /* NULL or empty uses OS routing. */
    const char* const* headers; /* Optional array of "Name: Value" strings. */
    size_t headers_len;
} SpConfig;

typedef struct SpMetadata {
    const char* ip;
    const char* isp;
    const char* city;
    const char* region;
    const char* country;
    const char* colo;
    const char* server_ip;
    const char* http_version;
    double dns_ms;
    double tcp_connect_ms;
    double tls_handshake_ms;
} SpMetadata;

typedef struct SpTransferSample {
    double elapsed_s;
    uint64_t bytes;
    double mbps;
} SpTransferSample;

typedef struct SpLatencyStats {
    double min_ms;
    double avg_ms;
    double median_ms;
    double p95_ms;
    double max_ms;
    double jitter_ms;
    size_t sent;
    size_t received;
    double packet_loss_pct;
} SpLatencyStats;

typedef struct SpTransferStats {
    double mbps;
    double peak_mbps;
    uint64_t bytes;
    double elapsed_s;
} SpTransferStats;

typedef struct SpQualityRating {
    const char* grade;
    const char* label;
    uint8_t valid;
} SpQualityRating;

typedef struct SpBufferbloatRating {
    const char* grade;
    const char* label;
    double delta_ms;
    uint8_t valid;
} SpBufferbloatRating;

typedef struct SpEvent {
    uint8_t kind;
    uint8_t phase;
    uint8_t has_rtt;
    uint8_t error_kind;
    SpMetadata metadata;
    double rtt_ms;
    size_t ping_seq;
    size_t ping_total;
    SpTransferSample sample;
    double progress;
    const char* error_message;
} SpEvent;

/* Read-only borrowed view into an SpModel. Valid until next mutation or destroy. */
typedef struct SpSnapshot {
    uint8_t phase;
    uint8_t has_latency;
    uint8_t has_dl_loaded_latency;
    uint8_t has_ul_loaded_latency;
    uint8_t has_download;
    uint8_t has_upload;
    uint8_t has_error;
    uint8_t error_kind;
    size_t run_id;
    size_t stream_count;
    uint64_t phase_duration_s;
    const char* endpoint;
    SpMetadata metadata;
    size_t pings_sent;
    size_t pings_total;
    const double* ping_samples_ms;
    size_t ping_samples_len;
    SpLatencyStats latency;
    SpLatencyStats dl_loaded_latency;
    SpLatencyStats ul_loaded_latency;
    double download_progress;
    double download_current_mbps;
    uint64_t download_bytes;
    double download_elapsed_s;
    const SpTransferSample* download_samples;
    size_t download_samples_len;
    SpTransferStats download;
    double upload_progress;
    double upload_current_mbps;
    uint64_t upload_bytes;
    double upload_elapsed_s;
    const SpTransferSample* upload_samples;
    size_t upload_samples_len;
    SpTransferStats upload;
    const char* error_message;
} SpSnapshot;

typedef struct SpModel SpModel;
typedef struct SpRunner SpRunner;

typedef void (*SpEventCallback)(const SpEvent* event, void* userdata);

/* Static metadata helpers. Returned strings are static literals. */
const char* sp_version(void);
const char* sp_default_endpoint(void);
const char* sp_phase_label(uint8_t phase);

/* Validates raw_url. Returns 0 on success and writes normalized URL to out_buf.
 * Returns non-zero on error and writes message to err_buf (if non-NULL). */
int sp_validate_endpoint(
    const char* raw_url,
    char* out_buf,
    size_t out_cap,
    char* err_buf,
    size_t err_cap
);

/* Formatting helpers. Write NUL-terminated output into out_buf (if out_cap > 0)
 * and return the full byte length (excluding NUL). */
size_t sp_format_speed(double mbps, char* out_buf, size_t out_cap);
size_t sp_format_axis_speed(double mbps, char* out_buf, size_t out_cap);
size_t sp_format_axis_ms(double millis, char* out_buf, size_t out_cap);
size_t sp_format_bytes(uint64_t bytes, char* out_buf, size_t out_cap);
size_t sp_format_location(const SpMetadata* meta, char* out_buf, size_t out_cap);

/* Chart & analytics helpers. */
double sp_nice_axis_max(double value);
double sp_dial_ceiling_mbps(double peak_mbps);
double sp_speed_gauge_ratio(double mbps, double ceiling_mbps);
int sp_compute_quality_rating(
    const SpLatencyStats* latency,
    const SpTransferStats* download,
    const SpTransferStats* upload,
    SpQualityRating* out_rating
);
int sp_compute_bufferbloat_rating(
    const SpLatencyStats* unloaded,
    const SpLatencyStats* download_loaded,
    const SpLatencyStats* upload_loaded,
    SpBufferbloatRating* out_rating
);
void sp_compute_histogram(
    const double* values,
    size_t count,
    size_t bins,
    double min_val,
    double max_val,
    size_t* out_counts
);

/* Model lifecycle (wraps speedtest::Model and speedtest::update).
 * Caller owns the returned pointer and must free it with sp_model_destroy. */
SpModel* sp_model_create(const SpConfig* cfg);
void sp_model_destroy(SpModel* model);
void sp_model_reset(SpModel* model, const SpConfig* cfg);
void sp_model_apply_event(SpModel* model, const SpEvent* event);
void sp_model_snapshot(const SpModel* model, SpSnapshot* out_snapshot);
size_t sp_model_format_json(const SpModel* model, char* out_buf, size_t out_cap);

/* Runner lifecycle (wraps speedtest::run_speedtest with std::stop_source).
 * Caller owns the returned pointer and must free it with sp_runner_destroy.
 * sp_runner_cancel is thread-safe and may be called from another thread while
 * sp_runner_run is executing. */
SpRunner* sp_runner_create(void);
void sp_runner_destroy(SpRunner* runner);
void sp_runner_cancel(SpRunner* runner);
typedef enum SpRunStatus {
    SP_RUN_COMPLETED = 0,
    SP_RUN_CANCELLED = 1,
    SP_RUN_ERROR = -1,
    SP_RUN_BUSY = -2
} SpRunStatus;

/* Return value matches SpRunStatus. Concurrent calls on the same runner return SP_RUN_BUSY. */
int sp_runner_run(SpRunner* runner, const SpConfig* cfg, SpEventCallback callback, void* userdata);

#ifdef __cplusplus
}
#endif

#endif /* SPEEDTEST_C_H */
