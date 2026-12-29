#include "ffi/speedtest_c.h"

#include "core/domain.hpp"
#include "core/metrics.hpp"
#include "core/network.hpp"
#include "core/parse.hpp"
#include "core/state.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <mutex>
#include <new>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

struct SpModel {
    speedtest::Model m_inner;
    std::vector<SpTransferSample> m_dl_samples;
    std::vector<SpTransferSample> m_ul_samples;
};

struct SpRunner {
    std::mutex m_mutex;
    std::optional<std::stop_source> m_stop_source;
    std::atomic<bool> m_cancel_requested{false};
    std::atomic<bool> m_running{false};
};

namespace {

class RunFlagGuard {
public:
    explicit RunFlagGuard(std::atomic<bool>& flag) noexcept : m_flag(flag) {}
    ~RunFlagGuard() { m_flag.store(false, std::memory_order_release); }

    RunFlagGuard(const RunFlagGuard&) = delete;
    auto operator=(const RunFlagGuard&) -> RunFlagGuard& = delete;
    RunFlagGuard(RunFlagGuard&&) = delete;
    auto operator=(RunFlagGuard&&) -> RunFlagGuard& = delete;

private:
    std::atomic<bool>& m_flag;
};

} // namespace

// Keep a single process-wide libcurl global initialization alive.
static auto ensure_curl_initialized() -> void {
    static const speedtest::CurlGlobalGuard s_guard{};
    (void)s_guard;
}

static auto copy_cstr(std::string_view src, char* out_buf, std::size_t out_cap) noexcept -> std::size_t {
    if (out_buf != nullptr && out_cap > 0) {
        const std::size_t to_copy = std::min(src.size(), out_cap - 1);
        const std::span<char> dest{out_buf, out_cap};
        if (to_copy > 0) {
            std::memcpy(dest.data(), src.data(), to_copy);
        }
        dest.subspan(to_copy, 1).front() = '\0';
    }
    return src.size();
}

static auto safe_sv(const char* ptr) noexcept -> std::string_view {
    return ptr != nullptr ? std::string_view{ptr} : std::string_view{};
}

static auto to_cpp_config(const SpConfig* cfg) -> speedtest::SpeedTestConfig {
    speedtest::SpeedTestConfig out{};
    if (cfg == nullptr) {
        return out;
    }
    if (const auto endpoint = safe_sv(cfg->endpoint); !endpoint.empty()) {
        out.m_endpoint = std::string{endpoint};
    }
    if (cfg->ping_count > 0) {
        out.m_ping_count = cfg->ping_count;
    }
    if (cfg->stream_count > 0) {
        out.m_stream_count = cfg->stream_count;
    }
    if (cfg->phase_duration_s > 0) {
        out.m_phase_duration = std::chrono::seconds{static_cast<std::int64_t>(cfg->phase_duration_s)};
    }
    if (cfg->connect_timeout_s > 0) {
        out.m_connect_timeout_s = cfg->connect_timeout_s;
    }
    switch (cfg->ip_version) {
        case SP_IP_V4: out.m_ip_version = speedtest::IpVersion::V4; break;
        case SP_IP_V6: out.m_ip_version = speedtest::IpVersion::V6; break;
        case SP_IP_AUTO:
        default: out.m_ip_version = speedtest::IpVersion::Auto; break;
    }
    switch (cfg->backend) {
        case SP_BACKEND_LIBRESPEED: out.m_backend = speedtest::BackendKind::LibreSpeed; break;
        case SP_BACKEND_GENERIC: out.m_backend = speedtest::BackendKind::Generic; break;
        case SP_BACKEND_CLOUDFLARE:
        default: out.m_backend = speedtest::BackendKind::Cloudflare; break;
    }
    out.m_run_latency = cfg->skip_latency == 0;
    out.m_run_download = cfg->skip_download == 0;
    out.m_run_upload = cfg->skip_upload == 0;
    if (const auto proxy = safe_sv(cfg->proxy); !proxy.empty()) {
        out.m_proxy = std::string{proxy};
    }
    if (const auto iface = safe_sv(cfg->interface_name); !iface.empty()) {
        out.m_interface = std::string{iface};
    }
    if (cfg->headers != nullptr && cfg->headers_len > 0) {
        const std::span<const char* const> raw_headers{cfg->headers, cfg->headers_len};
        out.m_headers.reserve(raw_headers.size());
        for (const char* raw_hdr : raw_headers) {
            if (const auto hdr = safe_sv(raw_hdr); !hdr.empty()) {
                out.m_headers.emplace_back(hdr);
            }
        }
    }
    return out;
}

static auto to_cpp_metadata(const SpMetadata& meta) -> speedtest::Metadata {
    return speedtest::Metadata{
        .m_ip = std::string{safe_sv(meta.ip)},
        .m_isp = std::string{safe_sv(meta.isp)},
        .m_city = std::string{safe_sv(meta.city)},
        .m_region = std::string{safe_sv(meta.region)},
        .m_country = std::string{safe_sv(meta.country)},
        .m_colo = std::string{safe_sv(meta.colo)},
        .m_server_ip = std::string{safe_sv(meta.server_ip)},
        .m_http_version = std::string{safe_sv(meta.http_version)},
        .m_dns_ms = meta.dns_ms,
        .m_tcp_connect_ms = meta.tcp_connect_ms,
        .m_tls_handshake_ms = meta.tls_handshake_ms,
    };
}

static auto to_c_metadata(const speedtest::Metadata& meta) noexcept -> SpMetadata {
    return SpMetadata{
        .ip = meta.m_ip.c_str(),
        .isp = meta.m_isp.c_str(),
        .city = meta.m_city.c_str(),
        .region = meta.m_region.c_str(),
        .country = meta.m_country.c_str(),
        .colo = meta.m_colo.c_str(),
        .server_ip = meta.m_server_ip.c_str(),
        .http_version = meta.m_http_version.c_str(),
        .dns_ms = meta.m_dns_ms,
        .tcp_connect_ms = meta.m_tcp_connect_ms,
        .tls_handshake_ms = meta.m_tls_handshake_ms,
    };
}

static auto to_c_sample(const speedtest::TransferSample& sample) noexcept -> SpTransferSample {
    return SpTransferSample{
        .elapsed_s = sample.m_elapsed_s,
        .bytes = sample.m_bytes,
        .mbps = sample.m_mbps,
    };
}

static auto to_cpp_sample(const SpTransferSample& sample) noexcept -> speedtest::TransferSample {
    return speedtest::TransferSample{
        .m_elapsed_s = sample.elapsed_s,
        .m_bytes = sample.bytes,
        .m_mbps = sample.mbps,
    };
}

static auto to_c_latency(const speedtest::LatencyStats& lat) noexcept -> SpLatencyStats {
    return SpLatencyStats{
        .min_ms = lat.m_min_ms,
        .avg_ms = lat.m_avg_ms,
        .median_ms = lat.m_median_ms,
        .p95_ms = lat.m_p95_ms,
        .max_ms = lat.m_max_ms,
        .jitter_ms = lat.m_jitter_ms,
        .sent = lat.m_sent,
        .received = lat.m_received,
        .packet_loss_pct = lat.m_packet_loss_pct,
    };
}

static auto to_cpp_latency(const SpLatencyStats& lat) noexcept -> speedtest::LatencyStats {
    return speedtest::LatencyStats{
        .m_min_ms = lat.min_ms,
        .m_avg_ms = lat.avg_ms,
        .m_median_ms = lat.median_ms,
        .m_p95_ms = lat.p95_ms,
        .m_max_ms = lat.max_ms,
        .m_jitter_ms = lat.jitter_ms,
        .m_sent = lat.sent,
        .m_received = lat.received,
        .m_packet_loss_pct = lat.packet_loss_pct,
    };
}

static auto to_c_transfer(const speedtest::TransferStats& xfer) noexcept -> SpTransferStats {
    return SpTransferStats{
        .mbps = xfer.m_mbps,
        .peak_mbps = xfer.m_peak_mbps,
        .bytes = xfer.m_bytes,
        .elapsed_s = xfer.m_elapsed_s,
    };
}

static auto to_cpp_transfer(const SpTransferStats& xfer) noexcept -> speedtest::TransferStats {
    return speedtest::TransferStats{
        .m_mbps = xfer.mbps,
        .m_peak_mbps = xfer.peak_mbps,
        .m_bytes = xfer.bytes,
        .m_elapsed_s = xfer.elapsed_s,
    };
}

static auto to_cpp_phase(std::uint8_t raw) noexcept -> speedtest::Phase {
    switch (raw) {
        case SP_PHASE_METADATA: return speedtest::Phase::Metadata;
        case SP_PHASE_PING: return speedtest::Phase::Ping;
        case SP_PHASE_DOWNLOAD: return speedtest::Phase::Download;
        case SP_PHASE_UPLOAD: return speedtest::Phase::Upload;
        case SP_PHASE_COMPLETE: return speedtest::Phase::Complete;
        case SP_PHASE_FAILED: return speedtest::Phase::Failed;
        case SP_PHASE_CANCELLED: return speedtest::Phase::Cancelled;
        case SP_PHASE_IDLE:
        default: return speedtest::Phase::Idle;
    }
}

static auto to_cpp_error_kind(std::uint8_t raw) noexcept -> speedtest::ErrorKind {
    switch (raw) {
        case SP_ERROR_INVALID_ARGUMENT: return speedtest::ErrorKind::InvalidArgument;
        case SP_ERROR_NETWORK: return speedtest::ErrorKind::Network;
        case SP_ERROR_TERMINAL: return speedtest::ErrorKind::Terminal;
        case SP_ERROR_CANCELLED: return speedtest::ErrorKind::Cancelled;
        case SP_ERROR_INTERNAL:
        default: return speedtest::ErrorKind::Internal;
    }
}

static auto sync_model_samples(SpModel& model) -> void {
    model.m_dl_samples.clear();
    model.m_dl_samples.reserve(model.m_inner.m_download_samples.size());
    for (const auto& sample : model.m_inner.m_download_samples) {
        model.m_dl_samples.push_back(to_c_sample(sample));
    }
    model.m_ul_samples.clear();
    model.m_ul_samples.reserve(model.m_inner.m_upload_samples.size());
    for (const auto& sample : model.m_inner.m_upload_samples) {
        model.m_ul_samples.push_back(to_c_sample(sample));
    }
}

static auto emit_c_msg(const speedtest::Msg& msg, SpEventCallback callback, void* userdata) noexcept -> void {
    if (callback == nullptr || msg.valueless_by_exception()) {
        return;
    }
    SpEvent event{};
    bool should_emit = true;
    try {
        std::visit(speedtest::Overloaded{
                       [&](const speedtest::PhaseChangedMsg& payload) noexcept -> void {
                           event.kind = SP_EVENT_PHASE_CHANGED;
                           event.phase = static_cast<std::uint8_t>(payload.m_phase);
                       },
                       [&](const speedtest::MetadataReceivedMsg& payload) noexcept -> void {
                           event.kind = SP_EVENT_METADATA_RECEIVED;
                           event.metadata = to_c_metadata(payload.m_metadata);
                       },
                       [&](const speedtest::PingSampledMsg& payload) noexcept -> void {
                           event.kind = SP_EVENT_PING_SAMPLED;
                           event.has_rtt = payload.m_rtt_ms.has_value() ? 1U : 0U;
                           event.rtt_ms = payload.m_rtt_ms.value_or(0.0);
                           event.ping_seq = payload.m_sequence;
                           event.ping_total = payload.m_total;
                       },
                       [&](const speedtest::LoadedLatencyMsg& payload) noexcept -> void {
                           event.kind = SP_EVENT_LOADED_LATENCY;
                           event.phase = static_cast<std::uint8_t>(payload.m_phase);
                           event.has_rtt = 1U;
                           event.rtt_ms = payload.m_rtt_ms;
                       },
                       [&](const speedtest::DownloadProgressedMsg& payload) noexcept -> void {
                           event.kind = SP_EVENT_DOWNLOAD_PROGRESSED;
                           event.sample = to_c_sample(payload.m_sample);
                           event.progress = payload.m_progress;
                       },
                       [&](const speedtest::UploadProgressedMsg& payload) noexcept -> void {
                           event.kind = SP_EVENT_UPLOAD_PROGRESSED;
                           event.sample = to_c_sample(payload.m_sample);
                           event.progress = payload.m_progress;
                       },
                       [&](const speedtest::TestFinishedMsg& payload) noexcept -> void {
                           event.kind = SP_EVENT_FINISHED;
                           event.phase = SP_PHASE_COMPLETE;
                           event.metadata = to_c_metadata(payload.m_result.m_metadata);
                       },
                       [&](const speedtest::TestFailedMsg& payload) noexcept -> void {
                           event.kind = SP_EVENT_FAILED;
                           event.phase = SP_PHASE_FAILED;
                           event.error_kind = static_cast<std::uint8_t>(payload.m_error.m_kind);
                           event.error_message = payload.m_error.m_message.c_str();
                       },
                       [&](const speedtest::TestCancelledMsg&) noexcept -> void {
                           event.kind = SP_EVENT_CANCELLED;
                           event.phase = SP_PHASE_CANCELLED;
                       },
                       [&](const auto&) noexcept -> void { should_emit = false; },
                   },
                   msg);
    } catch (...) {
        return;
    }

    if (should_emit) {
        callback(&event, userdata);
    }
}

static_assert(std::is_standard_layout_v<SpConfig>);
static_assert(std::is_trivially_copyable_v<SpConfig>);
static_assert(std::is_standard_layout_v<SpTransferSample>);
static_assert(std::is_trivially_copyable_v<SpTransferSample>);
static_assert(std::is_standard_layout_v<SpLatencyStats>);
static_assert(std::is_trivially_copyable_v<SpLatencyStats>);
static_assert(std::is_standard_layout_v<SpTransferStats>);
static_assert(std::is_trivially_copyable_v<SpTransferStats>);
static_assert(std::is_standard_layout_v<SpEvent>);
static_assert(std::is_trivially_copyable_v<SpEvent>);
static_assert(std::is_standard_layout_v<SpSnapshot>);
static_assert(std::is_trivially_copyable_v<SpSnapshot>);

extern "C" {

auto sp_version(void) -> const char* {
    return "0.1.0";
}

auto sp_default_endpoint(void) -> const char* {
    return "https://speed.cloudflare.com";
}

auto sp_phase_label(std::uint8_t phase) -> const char* {
    return speedtest::phase_label(to_cpp_phase(phase)).data();
}

auto sp_validate_endpoint(const char* raw_url, char* out_buf, std::size_t out_cap, char* err_buf, std::size_t err_cap)
    -> int {
    try {
        const auto res = speedtest::validate_endpoint(safe_sv(raw_url));
        if (!res) {
            copy_cstr(res.error().m_message, err_buf, err_cap);
            return -1;
        }
        copy_cstr(*res, out_buf, out_cap);
        return 0;
    } catch (const std::exception& exc) {
        copy_cstr(exc.what(), err_buf, err_cap);
        return -1;
    } catch (...) {
        copy_cstr("unknown validation error", err_buf, err_cap);
        return -1;
    }
}

auto sp_format_speed(double mbps, char* out_buf, std::size_t out_cap) -> std::size_t {
    try {
        return copy_cstr(speedtest::format_speed(mbps), out_buf, out_cap);
    } catch (...) {
        return copy_cstr("0.00 Mbps", out_buf, out_cap);
    }
}

auto sp_format_axis_speed(double mbps, char* out_buf, std::size_t out_cap) -> std::size_t {
    try {
        return copy_cstr(speedtest::format_axis_speed(mbps), out_buf, out_cap);
    } catch (...) {
        return copy_cstr("0", out_buf, out_cap);
    }
}

auto sp_format_axis_ms(double millis, char* out_buf, std::size_t out_cap) -> std::size_t {
    try {
        return copy_cstr(speedtest::format_axis_ms(millis), out_buf, out_cap);
    } catch (...) {
        return copy_cstr("0", out_buf, out_cap);
    }
}

auto sp_format_bytes(std::uint64_t bytes, char* out_buf, std::size_t out_cap) -> std::size_t {
    try {
        return copy_cstr(speedtest::format_bytes(bytes), out_buf, out_cap);
    } catch (...) {
        return copy_cstr("0 B", out_buf, out_cap);
    }
}

auto sp_format_location(const SpMetadata* meta, char* out_buf, std::size_t out_cap) -> std::size_t {
    if (meta == nullptr) {
        return copy_cstr("Unknown", out_buf, out_cap);
    }
    try {
        return copy_cstr(speedtest::format_location(to_cpp_metadata(*meta)), out_buf, out_cap);
    } catch (...) {
        return copy_cstr("Unknown", out_buf, out_cap);
    }
}

auto sp_nice_axis_max(double value) -> double {
    return speedtest::nice_axis_max(value);
}

auto sp_dial_ceiling_mbps(double peak_mbps) -> double {
    return speedtest::dial_ceiling_mbps(peak_mbps);
}

auto sp_speed_gauge_ratio(double mbps, double ceiling_mbps) -> double {
    return speedtest::speed_gauge_ratio(mbps, ceiling_mbps);
}

auto sp_compute_quality_rating(const SpLatencyStats* latency,
                               const SpTransferStats* download, // NOLINT(bugprone-easily-swappable-parameters)
                               const SpTransferStats* upload,
                               SpQualityRating* out_rating) -> int {
    if (out_rating == nullptr) {
        return 0;
    }
    *out_rating = SpQualityRating{.grade = "", .label = "", .valid = 0};
    const auto lat = latency != nullptr ? std::optional{to_cpp_latency(*latency)} : std::nullopt;
    const auto down = download != nullptr ? std::optional{to_cpp_transfer(*download)} : std::nullopt;
    const auto upl = upload != nullptr ? std::optional{to_cpp_transfer(*upload)} : std::nullopt;
    const auto rating = speedtest::compute_quality_rating(lat, down, upl);
    if (!rating) {
        return 0;
    }
    *out_rating = SpQualityRating{
        .grade = rating->m_grade.data(), // NOLINT(bugprone-suspicious-stringview-data-usage)
        .label = rating->m_label.data(), // NOLINT(bugprone-suspicious-stringview-data-usage)
        .valid = 1,
    };
    return 1;
}

auto sp_compute_bufferbloat_rating(const SpLatencyStats* unloaded, // NOLINT(bugprone-easily-swappable-parameters)
                                   const SpLatencyStats* download_loaded,
                                   const SpLatencyStats* upload_loaded,
                                   SpBufferbloatRating* out_rating) -> int {
    if (out_rating == nullptr) {
        return 0;
    }
    *out_rating = SpBufferbloatRating{.grade = "", .label = "", .delta_ms = 0.0, .valid = 0};
    const auto base = unloaded != nullptr ? std::optional{to_cpp_latency(*unloaded)} : std::nullopt;
    const auto dl_lat = download_loaded != nullptr ? std::optional{to_cpp_latency(*download_loaded)} : std::nullopt;
    const auto ul_lat = upload_loaded != nullptr ? std::optional{to_cpp_latency(*upload_loaded)} : std::nullopt;
    const auto rating = speedtest::compute_bufferbloat_rating(base, dl_lat, ul_lat);
    if (!rating) {
        return 0;
    }
    *out_rating = SpBufferbloatRating{
        .grade = rating->m_grade.data(), // NOLINT(bugprone-suspicious-stringview-data-usage)
        .label = rating->m_label.data(), // NOLINT(bugprone-suspicious-stringview-data-usage)
        .delta_ms = rating->m_delta_ms,
        .valid = 1,
    };
    return 1;
}

auto sp_compute_histogram(const double* values,
                          std::size_t count, // NOLINT(bugprone-easily-swappable-parameters)
                          std::size_t bins,
                          double min_val,
                          double max_val,
                          std::size_t* out_counts) -> void {
    if (out_counts == nullptr || bins == 0) {
        return;
    }
    try {
        const std::span<const double> view =
            (values != nullptr && count > 0) ? std::span<const double>{values, count} : std::span<const double>{};
        const auto result = speedtest::compute_histogram(view, bins, min_val, max_val);
        std::copy_n(result.data(), std::min(bins, result.size()), out_counts);
    } catch (...) {
        std::fill_n(out_counts, bins, std::size_t{0});
    }
}

auto sp_model_create(const SpConfig* cfg) -> SpModel* {
    try {
        auto* model = new (std::nothrow) SpModel{
            .m_inner = speedtest::initial_model(to_cpp_config(cfg), speedtest::TerminalSize{}, false),
            .m_dl_samples = {},
            .m_ul_samples = {},
        };
        return model;
    } catch (...) {
        return nullptr;
    }
}

auto sp_model_destroy(SpModel* model) -> void { // NOLINT(misc-const-correctness)
    delete model;                               // NOLINT(cppcoreguidelines-owning-memory)
}

auto sp_model_reset(SpModel* model, const SpConfig* cfg) -> void {
    if (model == nullptr) {
        return;
    }
    try {
        const std::size_t next_run = model->m_inner.m_run_id + 1;
        auto inner = speedtest::initial_model(to_cpp_config(cfg), speedtest::TerminalSize{}, false);
        inner.m_run_id = next_run;
        inner.m_phase = speedtest::Phase::Metadata;
        model->m_inner = std::move(inner);
        model->m_dl_samples.clear();
        model->m_ul_samples.clear();
    } catch (...) {
        model->m_inner.m_phase = speedtest::Phase::Failed;
    }
}

auto sp_model_apply_event(SpModel* model, const SpEvent* event) -> void {
    if (model == nullptr || event == nullptr) {
        return;
    }
    try {
        speedtest::Msg msg{};
        switch (event->kind) {
            case SP_EVENT_PHASE_CHANGED: msg = speedtest::PhaseChangedMsg{.m_phase = to_cpp_phase(event->phase)}; break;
            case SP_EVENT_METADATA_RECEIVED:
                msg = speedtest::MetadataReceivedMsg{.m_metadata = to_cpp_metadata(event->metadata)};
                break;
            case SP_EVENT_PING_SAMPLED:
                msg = speedtest::PingSampledMsg{
                    .m_rtt_ms = event->has_rtt != 0 ? std::optional{event->rtt_ms} : std::nullopt,
                    .m_sequence = event->ping_seq,
                    .m_total = event->ping_total,
                };
                break;
            case SP_EVENT_LOADED_LATENCY:
                msg = speedtest::LoadedLatencyMsg{
                    .m_phase = to_cpp_phase(event->phase),
                    .m_rtt_ms = event->rtt_ms,
                };
                break;
            case SP_EVENT_DOWNLOAD_PROGRESSED:
                msg = speedtest::DownloadProgressedMsg{
                    .m_sample = to_cpp_sample(event->sample),
                    .m_progress = event->progress,
                };
                break;
            case SP_EVENT_UPLOAD_PROGRESSED:
                msg = speedtest::UploadProgressedMsg{
                    .m_sample = to_cpp_sample(event->sample),
                    .m_progress = event->progress,
                };
                break;
            case SP_EVENT_FINISHED:
                msg = speedtest::TestFinishedMsg{
                    .m_result = speedtest::to_test_result(model->m_inner),
                };
                break;
            case SP_EVENT_FAILED:
                msg = speedtest::TestFailedMsg{
                    .m_error =
                        speedtest::AppError{
                            .m_kind = to_cpp_error_kind(event->error_kind),
                            .m_message = std::string{safe_sv(event->error_message)},
                        },
                };
                break;
            case SP_EVENT_CANCELLED: msg = speedtest::TestCancelledMsg{}; break;
            default: return;
        }
        model->m_inner = speedtest::update(std::move(model->m_inner), msg);
        if (event->kind == SP_EVENT_DOWNLOAD_PROGRESSED || event->kind == SP_EVENT_UPLOAD_PROGRESSED ||
            event->kind == SP_EVENT_FINISHED) {
            sync_model_samples(*model);
        }
    } catch (const std::exception& exc) {
        model->m_inner.m_phase = speedtest::Phase::Failed;
        model->m_inner.m_error = speedtest::AppError{.m_kind = speedtest::ErrorKind::Internal, .m_message = exc.what()};
    } catch (...) {
        model->m_inner.m_phase = speedtest::Phase::Failed;
    }
}

auto sp_model_snapshot(const SpModel* model, SpSnapshot* out_snapshot) -> void {
    if (out_snapshot == nullptr) {
        return;
    }
    *out_snapshot = SpSnapshot{};
    if (model == nullptr) {
        return;
    }
    const auto& inner = model->m_inner;
    out_snapshot->phase = static_cast<std::uint8_t>(inner.m_phase);
    out_snapshot->run_id = inner.m_run_id;
    out_snapshot->stream_count = inner.m_config.m_stream_count;
    out_snapshot->phase_duration_s =
        static_cast<std::uint64_t>(std::max<std::int64_t>(1, inner.m_config.m_phase_duration.count()));
    out_snapshot->endpoint = inner.m_config.m_endpoint.c_str();
    out_snapshot->metadata = to_c_metadata(inner.m_metadata);
    out_snapshot->pings_sent = inner.m_pings_sent;
    out_snapshot->pings_total = inner.m_pings_total;
    out_snapshot->ping_samples_ms = inner.m_ping_samples_ms.data();
    out_snapshot->ping_samples_len = inner.m_ping_samples_ms.size();
    if (inner.m_latency) {
        out_snapshot->has_latency = 1;
        out_snapshot->latency = to_c_latency(*inner.m_latency);
    }
    if (inner.m_dl_loaded_latency) {
        out_snapshot->has_dl_loaded_latency = 1;
        out_snapshot->dl_loaded_latency = to_c_latency(*inner.m_dl_loaded_latency);
    }
    if (inner.m_ul_loaded_latency) {
        out_snapshot->has_ul_loaded_latency = 1;
        out_snapshot->ul_loaded_latency = to_c_latency(*inner.m_ul_loaded_latency);
    }
    out_snapshot->download_progress = inner.m_download_progress;
    out_snapshot->download_current_mbps = inner.m_download_current_mbps;
    out_snapshot->download_bytes = inner.m_download_bytes;
    out_snapshot->download_elapsed_s = inner.m_download_elapsed_s;
    out_snapshot->download_samples = model->m_dl_samples.data();
    out_snapshot->download_samples_len = model->m_dl_samples.size();
    if (inner.m_download) {
        out_snapshot->has_download = 1;
        out_snapshot->download = to_c_transfer(*inner.m_download);
    }
    out_snapshot->upload_progress = inner.m_upload_progress;
    out_snapshot->upload_current_mbps = inner.m_upload_current_mbps;
    out_snapshot->upload_bytes = inner.m_upload_bytes;
    out_snapshot->upload_elapsed_s = inner.m_upload_elapsed_s;
    out_snapshot->upload_samples = model->m_ul_samples.data();
    out_snapshot->upload_samples_len = model->m_ul_samples.size();
    if (inner.m_upload) {
        out_snapshot->has_upload = 1;
        out_snapshot->upload = to_c_transfer(*inner.m_upload);
    }
    if (inner.m_error) {
        out_snapshot->has_error = 1;
        out_snapshot->error_kind = static_cast<std::uint8_t>(inner.m_error->m_kind);
        out_snapshot->error_message = inner.m_error->m_message.c_str();
    }
}

auto sp_model_format_json(const SpModel* model, char* out_buf, std::size_t out_cap) -> std::size_t {
    if (model == nullptr) {
        return copy_cstr("{}", out_buf, out_cap);
    }
    try {
        return copy_cstr(speedtest::format_json_result(speedtest::to_test_result(model->m_inner)), out_buf, out_cap);
    } catch (...) {
        return copy_cstr("{}", out_buf, out_cap);
    }
}

auto sp_runner_create(void) -> SpRunner* {
    try {
        ensure_curl_initialized();
        return new (std::nothrow) SpRunner{}; // NOLINT(cppcoreguidelines-owning-memory)
    } catch (...) {
        return nullptr;
    }
}

auto sp_runner_destroy(SpRunner* runner) -> void { // NOLINT(misc-const-correctness)
    delete runner;                                 // NOLINT(cppcoreguidelines-owning-memory)
}

auto sp_runner_cancel(SpRunner* runner) -> void {
    if (runner == nullptr) {
        return;
    }
    runner->m_cancel_requested.store(true, std::memory_order_release);
    const std::scoped_lock lock{runner->m_mutex};
    if (runner->m_stop_source) {
        runner->m_stop_source->request_stop();
    }
}

auto sp_runner_run(SpRunner* runner, const SpConfig* cfg, SpEventCallback callback, void* userdata) -> int {
    if (runner == nullptr) {
        return SP_RUN_ERROR;
    }
    bool expected = false;
    if (!runner->m_running.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        emit_c_msg(
            speedtest::TestFailedMsg{
                .m_error =
                    speedtest::AppError{
                        .m_kind = speedtest::ErrorKind::InvalidArgument,
                        .m_message = "speedtest runner is already executing",
                    },
            },
            callback, userdata);
        return SP_RUN_BUSY;
    }
    const RunFlagGuard run_guard{runner->m_running};

    try {
        ensure_curl_initialized();
        const auto config = to_cpp_config(cfg);
        const std::stop_source stop_source{};
        {
            const std::scoped_lock lock{runner->m_mutex};
            runner->m_cancel_requested.store(false, std::memory_order_release);
            runner->m_stop_source.emplace(stop_source);
        }

        const auto stop_token = stop_source.get_token();
        const auto emit = [callback, userdata](const speedtest::Msg& msg) -> void {
            emit_c_msg(msg, callback, userdata);
        };
        const auto res = speedtest::run_speedtest(config, emit, stop_token);

        {
            const std::scoped_lock lock{runner->m_mutex};
            runner->m_stop_source.reset();
        }

        if (!res) {
            if (res.error().m_kind == speedtest::ErrorKind::Cancelled || stop_token.stop_requested() ||
                runner->m_cancel_requested.load(std::memory_order_acquire)) {
                emit_c_msg(speedtest::TestCancelledMsg{}, callback, userdata);
                return SP_RUN_CANCELLED;
            }
            emit_c_msg(speedtest::TestFailedMsg{.m_error = res.error()}, callback, userdata);
            return SP_RUN_ERROR;
        }
        return SP_RUN_COMPLETED;
    } catch (const std::exception& exc) {
        {
            const std::scoped_lock lock{runner->m_mutex};
            runner->m_stop_source.reset();
        }
        emit_c_msg(
            speedtest::TestFailedMsg{
                .m_error =
                    speedtest::AppError{
                        .m_kind = speedtest::ErrorKind::Internal,
                        .m_message = exc.what(),
                    },
            },
            callback, userdata);
        return SP_RUN_ERROR;
    } catch (...) {
        {
            const std::scoped_lock lock{runner->m_mutex};
            runner->m_stop_source.reset();
        }
        emit_c_msg(
            speedtest::TestFailedMsg{
                .m_error =
                    speedtest::AppError{
                        .m_kind = speedtest::ErrorKind::Internal,
                        .m_message = "unknown error in speedtest runner",
                    },
            },
            callback, userdata);
        return SP_RUN_ERROR;
    }
}

} // extern "C"
