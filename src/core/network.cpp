#include "core/network.hpp"

#include "core/domain.hpp"
#include "core/metrics.hpp"
#include "core/parse.hpp"

#include <curl/curl.h>
#include <curl/easy.h>
#include <curl/multi.h>
#include <curl/system.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace speedtest {

using Clock = std::chrono::steady_clock;

static constexpr std::size_t MAX_RESPONSE_BYTES = 64UZ * BYTES_PER_KIB;
static constexpr std::size_t UPLOAD_BUFFER_BYTES = 64UZ * BYTES_PER_KIB;
static constexpr double SAMPLE_INTERVAL_S = 0.10;
static constexpr int MULTI_POLL_TIMEOUT_MS = 50;
static constexpr std::size_t SERVER_TIMING_PREFIX_LEN = 14;
static constexpr std::size_t CLOUDFLARE_HOST_SHARDS = 4;
static constexpr long MAX_REDIRECTS = 3L;
static constexpr long PING_TIMEOUT_SECONDS = 5L;
static constexpr long TRANSFER_TIMEOUT_MARGIN_SECONDS = 10;
static constexpr long HTTP_OK_MIN = 200;
static constexpr long HTTP_OK_MAX = 300;
static constexpr double MICROSECONDS_PER_MS = 1000.0;
static constexpr std::size_t SAMPLE_RESERVE_SLACK = 8;
static constexpr double ADAPTIVE_CHUNK_TARGET_S = 2.5;
static constexpr std::size_t MIN_CHUNK_BYTES = 1UZ * BYTES_PER_MIB;
static constexpr std::size_t MAX_DOWNLOAD_CHUNK_BYTES = 256UZ * BYTES_PER_MIB;
static constexpr std::size_t MAX_UPLOAD_CHUNK_BYTES = 64UZ * BYTES_PER_MIB;
static constexpr double LOADED_PROBE_INTERVAL_S = 0.40;

// Immutable zero-filled payload chunk reused across all upload streams.
static const std::array<char, UPLOAD_BUFFER_BYTES> s_upload_payload{};

namespace {
struct CurlEasyDeleter {
    auto operator()(CURL* handle) const noexcept -> void {
        if (handle != nullptr) {
            curl_easy_cleanup(handle);
        }
    }
};

struct CurlMultiDeleter {
    auto operator()(CURLM* handle) const noexcept -> void {
        if (handle != nullptr) {
            curl_multi_cleanup(handle);
        }
    }
};

struct CurlSlistDeleter {
    auto operator()(curl_slist* list) const noexcept -> void {
        if (list != nullptr) {
            curl_slist_free_all(list);
        }
    }
};

using CurlEasy = std::unique_ptr<CURL, CurlEasyDeleter>;
using CurlMulti = std::unique_ptr<CURLM, CurlMultiDeleter>;
using CurlSlist = std::unique_ptr<curl_slist, CurlSlistDeleter>;

struct ResponseBuffer {
    std::string m_body;
    std::size_t m_limit = MAX_RESPONSE_BYTES;
};

struct HeaderTimingState {
    std::optional<double> m_server_duration_ms;
};

struct DownloadStreamState {
    std::uint64_t m_bytes = 0;
    std::size_t m_chunk_size = 0;
    std::string m_base_url;
    std::string m_url;
    CurlEasy m_handle;
};

struct UploadStreamState {
    std::uint64_t m_sent_total = 0;
    std::size_t m_chunk_remaining = 0;
    std::size_t m_chunk_size = 0;
    std::string m_base_url;
    std::string m_url;
    CurlEasy m_handle;
};

struct TransferDrainState {
    double m_elapsed_s = 0.0;
    double m_target_s = 0.0;
    double m_last_total_mbps = 0.0;
    int m_still_running = 0;
    std::optional<std::string> m_first_error{};
};

struct LoadedProbeState {
    CurlEasy m_handle;
    std::string m_url;
    HeaderTimingState m_timing{};
    bool m_in_flight = false;
    double m_next_probe_s = 0.0;
    std::vector<double> m_rtts_ms{};
};

struct TransferResultWithLoaded {
    TransferStats m_stats{};
    std::optional<LatencyStats> m_loaded_latency{};
};
} // namespace

static auto write_bounded_callback(const char* ptr, std::size_t size, std::size_t nmemb, void* userdata)
    -> std::size_t {
    auto* buf = static_cast<ResponseBuffer*>(userdata);
    const std::size_t incoming = size * nmemb;
    if (buf->m_body.size() >= buf->m_limit) {
        return incoming;
    }
    const std::size_t to_copy = std::min(incoming, buf->m_limit - buf->m_body.size());
    buf->m_body.append(ptr, to_copy);
    return incoming;
}

static auto header_timing_callback(const char* buffer, std::size_t size, std::size_t nitems, void* userdata)
    -> std::size_t {
    auto* state = static_cast<HeaderTimingState*>(userdata);
    const std::size_t total = size * nitems;
    const std::string_view line{buffer, total};
    if (line.size() >= SERVER_TIMING_PREFIX_LEN &&
        (line.starts_with("server-timing:") || line.starts_with("Server-Timing:"))) {
        if (const auto parsed = parse_server_timing_ms(line)) {
            state->m_server_duration_ms = *parsed;
        }
    }
    return total;
}

static auto discard_download_callback(char* /*ptr*/, std::size_t size, std::size_t nmemb, void* userdata)
    -> std::size_t {
    auto* stream = static_cast<DownloadStreamState*>(userdata);
    const std::size_t total = size * nmemb;
    stream->m_bytes += total;
    return total;
}

static auto upload_read_callback(char* dest, std::size_t size, std::size_t nitems, void* userdata) -> std::size_t {
    auto* stream = static_cast<UploadStreamState*>(userdata);
    const std::size_t capacity = size * nitems;
    if (capacity == 0 || stream->m_chunk_remaining == 0) {
        return 0;
    }
    const std::size_t count = std::min({capacity, stream->m_chunk_remaining, s_upload_payload.size()});
    std::copy_n(s_upload_payload.data(), count, dest);
    stream->m_chunk_remaining -= count;
    stream->m_sent_total += count;
    return count;
}

static auto ignore_body_callback(char* /*ptr*/, std::size_t size, std::size_t nmemb, void* /*userdata*/)
    -> std::size_t {
    return size * nmemb;
}

[[nodiscard]] static auto stream_base_url(const SpeedTestConfig& config, std::size_t stream_idx) -> std::string {
    if (config.m_endpoint == DEFAULT_ENDPOINT) {
        return std::format("https://t{}.speed.cloudflare.com", stream_idx % CLOUDFLARE_HOST_SHARDS);
    }
    return config.m_endpoint;
}

static auto append_custom_headers(CurlSlist list, const std::vector<std::string>& headers) -> CurlSlist {
    for (const auto& header : headers) {
        if (!header.empty()) {
            list.reset(curl_slist_append(list.release(), header.c_str()));
        }
    }
    return list;
}

static auto apply_common_easy_opts(CURL* easy, const SpeedTestConfig& config, const curl_slist* headers) -> void {
    curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(easy, CURLOPT_MAXREDIRS, MAX_REDIRECTS);
    curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT, static_cast<long>(config.m_connect_timeout_s));
    curl_easy_setopt(easy, CURLOPT_USERAGENT, "speedtest-cpp23/0.1.0");
    curl_easy_setopt(easy, CURLOPT_TCP_NODELAY, 1L);
    curl_easy_setopt(easy, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(easy, CURLOPT_SSL_VERIFYHOST, 2L);
    switch (config.m_ip_version) {
        case IpVersion::Auto: curl_easy_setopt(easy, CURLOPT_IPRESOLVE, CURL_IPRESOLVE_WHATEVER); break;
        case IpVersion::V4: curl_easy_setopt(easy, CURLOPT_IPRESOLVE, CURL_IPRESOLVE_V4); break;
        case IpVersion::V6: curl_easy_setopt(easy, CURLOPT_IPRESOLVE, CURL_IPRESOLVE_V6); break;
    }
    if (!config.m_proxy.empty()) {
        curl_easy_setopt(easy, CURLOPT_PROXY, config.m_proxy.c_str());
    }
    if (!config.m_interface.empty()) {
        curl_easy_setopt(easy, CURLOPT_INTERFACE, config.m_interface.c_str());
    }
    if (headers != nullptr) {
        curl_easy_setopt(easy, CURLOPT_HTTPHEADER, headers);
    }
}

[[nodiscard]] static auto fetch_small_get(const SpeedTestConfig& config,
                                          const std::string& url,
                                          const std::stop_token& stop_token) -> Result<std::string> {
    if (stop_token.stop_requested()) {
        return std::unexpected(AppError{.m_kind = ErrorKind::Cancelled, .m_message = "Cancelled"});
    }
    const CurlEasy easy{curl_easy_init()};
    if (!easy) {
        return std::unexpected(AppError{.m_kind = ErrorKind::Network, .m_message = "Failed to initialize CURL handle"});
    }
    const CurlSlist headers = append_custom_headers({}, config.m_headers);
    ResponseBuffer buf{};
    apply_common_easy_opts(easy.get(), config, headers.get());
    curl_easy_setopt(easy.get(), CURLOPT_URL, url.c_str());
    curl_easy_setopt(easy.get(), CURLOPT_TIMEOUT, static_cast<long>(config.m_connect_timeout_s));
    curl_easy_setopt(easy.get(), CURLOPT_WRITEFUNCTION, write_bounded_callback);
    curl_easy_setopt(easy.get(), CURLOPT_WRITEDATA, &buf);

    const CURLcode result_code = curl_easy_perform(easy.get());
    if (stop_token.stop_requested()) {
        return std::unexpected(AppError{.m_kind = ErrorKind::Cancelled, .m_message = "Cancelled"});
    }
    if (result_code != CURLE_OK) {
        return std::unexpected(AppError{
            .m_kind = ErrorKind::Network,
            .m_message = std::format("GET {} failed: {}", url, curl_easy_strerror(result_code)),
        });
    }
    long http_code = 0;
    curl_easy_getinfo(easy.get(), CURLINFO_RESPONSE_CODE, &http_code);
    if (http_code < HTTP_OK_MIN || http_code >= HTTP_OK_MAX) {
        return std::unexpected(AppError{
            .m_kind = ErrorKind::Network,
            .m_message = std::format("GET {} returned HTTP {}", url, http_code),
        });
    }
    return buf.m_body;
}

[[nodiscard]] static auto fetch_metadata(const SpeedTestConfig& config, const std::stop_token& stop_token) -> Metadata {
    Metadata meta{};
    if (const auto trace_body = fetch_small_get(config, config.m_endpoint + "/cdn-cgi/trace", stop_token)) {
        meta = parse_trace(*trace_body);
    }
    if (const auto json_body = fetch_small_get(config, config.m_endpoint + "/meta", stop_token)) {
        meta = merge_metadata(parse_meta_json(*json_body), meta);
    }
    return meta;
}

[[nodiscard]] static auto http_version_label(long version) noexcept -> std::string_view {
    switch (version) {
        case CURL_HTTP_VERSION_1_0: return "HTTP/1.0";
        case CURL_HTTP_VERSION_1_1: return "HTTP/1.1";
        case CURL_HTTP_VERSION_2_0: return "HTTP/2";
        case CURL_HTTP_VERSION_3: return "HTTP/3";
        default: return "";
    }
}

static auto capture_connection_diagnostics(CURL* easy, Metadata& meta) -> void {
    const char* primary_ip = nullptr;
    if (curl_easy_getinfo(easy, CURLINFO_PRIMARY_IP, &primary_ip) == CURLE_OK && primary_ip != nullptr) {
        meta.m_server_ip = primary_ip;
    }
    long http_ver = 0;
    if (curl_easy_getinfo(easy, CURLINFO_HTTP_VERSION, &http_ver) == CURLE_OK) {
        const auto label = http_version_label(http_ver);
        if (!label.empty()) {
            meta.m_http_version = std::string{label};
        }
    }
    curl_off_t namelookup_us = 0;
    curl_off_t connect_us = 0;
    curl_off_t appconnect_us = 0;
    curl_easy_getinfo(easy, CURLINFO_NAMELOOKUP_TIME_T, &namelookup_us);
    curl_easy_getinfo(easy, CURLINFO_CONNECT_TIME_T, &connect_us);
    curl_easy_getinfo(easy, CURLINFO_APPCONNECT_TIME_T, &appconnect_us);
    if (namelookup_us > 0 && meta.m_dns_ms <= 0.0) {
        meta.m_dns_ms = static_cast<double>(namelookup_us) / MICROSECONDS_PER_MS;
    }
    if (connect_us >= namelookup_us && connect_us > 0 && meta.m_tcp_connect_ms <= 0.0) {
        meta.m_tcp_connect_ms = static_cast<double>(connect_us - namelookup_us) / MICROSECONDS_PER_MS;
    }
    if (appconnect_us >= connect_us && appconnect_us > 0 && meta.m_tls_handshake_ms <= 0.0) {
        meta.m_tls_handshake_ms = static_cast<double>(appconnect_us - connect_us) / MICROSECONDS_PER_MS;
    }
}

[[nodiscard]] static auto
measure_latency(const SpeedTestConfig& config, Metadata& meta, const EmitFn& emit, const std::stop_token& stop_token)
    -> Result<std::optional<LatencyStats>> {
    emit(PhaseChangedMsg{.m_phase = Phase::Ping});

    const CurlEasy easy{curl_easy_init()};
    if (!easy) {
        return std::unexpected(AppError{.m_kind = ErrorKind::Network, .m_message = "Failed to initialize CURL handle"});
    }
    const std::string ping_url = config.m_endpoint + "/__down?bytes=0";
    const CurlSlist headers = append_custom_headers({}, config.m_headers);
    apply_common_easy_opts(easy.get(), config, headers.get());
    curl_easy_setopt(easy.get(), CURLOPT_URL, ping_url.c_str());
    curl_easy_setopt(easy.get(), CURLOPT_TIMEOUT, PING_TIMEOUT_SECONDS);
    curl_easy_setopt(easy.get(), CURLOPT_WRITEFUNCTION, ignore_body_callback);

    // Warm up TCP/TLS connection so subsequent keep-alive probes measure RTT cleanly.
    HeaderTimingState warmup_timing{};
    curl_easy_setopt(easy.get(), CURLOPT_HEADERFUNCTION, header_timing_callback);
    curl_easy_setopt(easy.get(), CURLOPT_HEADERDATA, &warmup_timing);
    if (curl_easy_perform(easy.get()) == CURLE_OK) {
        capture_connection_diagnostics(easy.get(), meta);
        emit(MetadataReceivedMsg{.m_metadata = meta});
    }

    std::vector<double> rtts_ms;
    rtts_ms.reserve(config.m_ping_count);
    for (std::size_t idx = 0; idx < config.m_ping_count; ++idx) {
        if (stop_token.stop_requested()) {
            return std::unexpected(AppError{.m_kind = ErrorKind::Cancelled, .m_message = "Cancelled"});
        }
        HeaderTimingState timing{};
        curl_easy_setopt(easy.get(), CURLOPT_HEADERDATA, &timing);

        const CURLcode result_code = curl_easy_perform(easy.get());
        std::optional<double> rtt_ms{};
        if (result_code == CURLE_OK) {
            curl_off_t pretransfer_us = 0;
            curl_off_t starttransfer_us = 0;
            curl_easy_getinfo(easy.get(), CURLINFO_PRETRANSFER_TIME_T, &pretransfer_us);
            curl_easy_getinfo(easy.get(), CURLINFO_STARTTRANSFER_TIME_T, &starttransfer_us);
            if (starttransfer_us >= pretransfer_us && starttransfer_us > 0) {
                double sample = static_cast<double>(starttransfer_us - pretransfer_us) / MICROSECONDS_PER_MS;
                if (timing.m_server_duration_ms && *timing.m_server_duration_ms > 0.0 &&
                    *timing.m_server_duration_ms < sample) {
                    sample -= *timing.m_server_duration_ms;
                }
                rtt_ms = sample;
                rtts_ms.push_back(sample);
            }
        }
        emit(PingSampledMsg{
            .m_rtt_ms = rtt_ms,
            .m_sequence = idx + 1,
            .m_total = config.m_ping_count,
        });
    }

    return compute_latency_stats(rtts_ms, config.m_ping_count);
}

static auto configure_loaded_probe(LoadedProbeState& probe, const SpeedTestConfig& config, const curl_slist* headers)
    -> void {
    probe.m_timing = HeaderTimingState{};
    apply_common_easy_opts(probe.m_handle.get(), config, headers);
    curl_easy_setopt(probe.m_handle.get(), CURLOPT_URL, probe.m_url.c_str());
    curl_easy_setopt(probe.m_handle.get(), CURLOPT_TIMEOUT, PING_TIMEOUT_SECONDS);
    curl_easy_setopt(probe.m_handle.get(), CURLOPT_WRITEFUNCTION, ignore_body_callback);
    curl_easy_setopt(probe.m_handle.get(), CURLOPT_HEADERFUNCTION, header_timing_callback);
    curl_easy_setopt(probe.m_handle.get(), CURLOPT_HEADERDATA, &probe.m_timing);
    curl_easy_setopt(probe.m_handle.get(), CURLOPT_PRIVATE, &probe);
}

[[nodiscard]] static auto read_probe_rtt_ms(CURL* easy, const HeaderTimingState& timing) -> std::optional<double> {
    curl_off_t pretransfer_us = 0;
    curl_off_t starttransfer_us = 0;
    curl_easy_getinfo(easy, CURLINFO_PRETRANSFER_TIME_T, &pretransfer_us);
    curl_easy_getinfo(easy, CURLINFO_STARTTRANSFER_TIME_T, &starttransfer_us);
    if (starttransfer_us < pretransfer_us || starttransfer_us <= 0) {
        return std::nullopt;
    }
    double sample = static_cast<double>(starttransfer_us - pretransfer_us) / MICROSECONDS_PER_MS;
    if (timing.m_server_duration_ms && *timing.m_server_duration_ms > 0.0 && *timing.m_server_duration_ms < sample) {
        sample -= *timing.m_server_duration_ms;
    }
    return sample;
}

template <class StreamState, class ConfigureFn, class RecycleFn>
static auto drain_completed_transfers(CURLM* multi,
                                      TransferDrainState& state,
                                      LoadedProbeState* probe,
                                      Phase phase,
                                      const EmitFn& emit,
                                      const ConfigureFn& configure_handle,
                                      const RecycleFn& recycle_stream) -> void {
    const CURLMsg* msg = nullptr;
    int msgs_left = 0;
    while ((msg = curl_multi_info_read(multi, &msgs_left)) != nullptr) {
        if (msg->msg != CURLMSG_DONE) {
            continue;
        }
        void* raw_ptr = nullptr;
        curl_easy_getinfo(msg->easy_handle, CURLINFO_PRIVATE, &raw_ptr);
        if (probe != nullptr && raw_ptr == probe) {
            curl_multi_remove_handle(multi, msg->easy_handle);
            probe->m_in_flight = false;
            probe->m_next_probe_s = state.m_elapsed_s + LOADED_PROBE_INTERVAL_S;
            if (msg->data.result == CURLE_OK) {
                if (const auto rtt = read_probe_rtt_ms(msg->easy_handle, probe->m_timing)) {
                    probe->m_rtts_ms.push_back(*rtt);
                    emit(LoadedLatencyMsg{.m_phase = phase, .m_rtt_ms = *rtt});
                }
            }
            continue;
        }
        auto* stream = static_cast<StreamState*>(raw_ptr);
        if (msg->data.result != CURLE_OK && !state.m_first_error) {
            state.m_first_error = curl_easy_strerror(msg->data.result);
        }
        curl_multi_remove_handle(multi, msg->easy_handle);
        if (state.m_elapsed_s < state.m_target_s && stream != nullptr && msg->data.result == CURLE_OK) {
            recycle_stream(*stream, state.m_last_total_mbps);
            configure_handle(*stream);
            curl_multi_add_handle(multi, stream->m_handle.get());
            state.m_still_running = 1;
        }
    }
}

[[nodiscard]] static auto init_loaded_probe(const SpeedTestConfig& config, const curl_slist* headers)
    -> LoadedProbeState {
    LoadedProbeState probe{
        .m_handle = CurlEasy{config.m_run_latency ? curl_easy_init() : nullptr},
        .m_url = config.m_endpoint + "/__down?bytes=0",
        .m_next_probe_s = LOADED_PROBE_INTERVAL_S,
    };
    if (probe.m_handle) {
        configure_loaded_probe(probe, config, headers);
    }
    return probe;
}

template <class StreamState>
static auto detach_all_handles(CURLM* multi,
                               const std::vector<std::unique_ptr<StreamState>>& streams,
                               LoadedProbeState& probe) noexcept -> void {
    if (probe.m_in_flight && probe.m_handle) {
        curl_multi_remove_handle(multi, probe.m_handle.get());
        probe.m_in_flight = false;
    }
    for (const auto& stream : streams) {
        curl_multi_remove_handle(multi, stream->m_handle.get());
    }
}

static auto maybe_schedule_loaded_probe(CURLM* multi,
                                        LoadedProbeState& probe,
                                        const SpeedTestConfig& config,
                                        const curl_slist* headers,
                                        TransferDrainState& drain) -> void {
    if (probe.m_handle && !probe.m_in_flight && drain.m_elapsed_s >= probe.m_next_probe_s &&
        drain.m_elapsed_s < drain.m_target_s) {
        configure_loaded_probe(probe, config, headers);
        curl_multi_add_handle(multi, probe.m_handle.get());
        probe.m_in_flight = true;
        drain.m_still_running = 1;
    }
}

template <class StreamState, class InitFn, class ConfigureFn, class RecycleFn, class BytesFn, class MakeMsgFn>
[[nodiscard]] static auto run_multi_transfer(const SpeedTestConfig& config,
                                             Phase phase,
                                             std::string_view label,
                                             const EmitFn& emit,
                                             const std::stop_token& stop_token,
                                             const InitFn& init_stream,
                                             const ConfigureFn& configure_handle,
                                             const RecycleFn& recycle_stream,
                                             const BytesFn& bytes_of,
                                             const MakeMsgFn& make_msg) -> Result<TransferResultWithLoaded> {
    emit(PhaseChangedMsg{.m_phase = phase});

    const CurlMulti multi{curl_multi_init()};
    if (!multi) {
        return std::unexpected(
            AppError{.m_kind = ErrorKind::Network, .m_message = "Failed to initialize CURL multi handle"});
    }

    std::vector<std::unique_ptr<StreamState>> streams;
    streams.reserve(config.m_stream_count);
    for (std::size_t idx = 0; idx < config.m_stream_count; ++idx) {
        auto stream = std::make_unique<StreamState>();
        stream->m_handle.reset(curl_easy_init());
        if (!stream->m_handle) {
            return std::unexpected(AppError{
                .m_kind = ErrorKind::Network,
                .m_message = std::format("Failed to initialize {} handle", label),
            });
        }
        init_stream(*stream, idx);
        configure_handle(*stream);
        curl_multi_add_handle(multi.get(), stream->m_handle.get());
        streams.push_back(std::move(stream));
    }

    const auto total_bytes_fn = [&streams, &bytes_of] noexcept -> std::uint64_t {
        std::uint64_t sum = 0;
        for (const auto& stream : streams) {
            sum += bytes_of(*stream);
        }
        return sum;
    };

    const CurlSlist probe_headers = append_custom_headers({}, config.m_headers);
    LoadedProbeState probe = init_loaded_probe(config, probe_headers.get());
    LoadedProbeState* probe_ptr = probe.m_handle ? &probe : nullptr;

    const auto target_s = static_cast<double>(config.m_phase_duration.count());
    const auto start = Clock::now();
    auto last_sample_time = start;
    std::uint64_t last_sample_bytes = 0;
    std::vector<TransferSample> samples;
    samples.reserve(static_cast<std::size_t>(target_s / SAMPLE_INTERVAL_S) + SAMPLE_RESERVE_SLACK);
    TransferDrainState drain{.m_elapsed_s = 0.0, .m_target_s = target_s};

    while (true) {
        if (stop_token.stop_requested()) {
            detach_all_handles(multi.get(), streams, probe);
            return std::unexpected(AppError{.m_kind = ErrorKind::Cancelled, .m_message = "Cancelled"});
        }

        const auto multi_code = curl_multi_perform(multi.get(), &drain.m_still_running);
        if (multi_code != CURLM_OK) {
            drain.m_first_error = curl_multi_strerror(multi_code);
            break;
        }

        const auto now = Clock::now();
        drain.m_elapsed_s = std::chrono::duration<double>(now - start).count();

        drain_completed_transfers<StreamState, ConfigureFn, RecycleFn>(multi.get(), drain, probe_ptr, phase, emit,
                                                                       configure_handle, recycle_stream);
        maybe_schedule_loaded_probe(multi.get(), probe, config, probe_headers.get(), drain);

        const double delta_t = std::chrono::duration<double>(now - last_sample_time).count();
        if (delta_t >= SAMPLE_INTERVAL_S || drain.m_elapsed_s >= target_s) {
            const std::uint64_t bytes = total_bytes_fn();
            const double inst_mbps = compute_mbps(bytes - last_sample_bytes, delta_t);
            drain.m_last_total_mbps = inst_mbps;
            const TransferSample sample{
                .m_elapsed_s = drain.m_elapsed_s,
                .m_bytes = bytes,
                .m_mbps = inst_mbps,
            };
            samples.push_back(sample);
            emit(make_msg(sample, std::clamp(drain.m_elapsed_s / target_s, 0.0, 1.0)));
            last_sample_time = now;
            last_sample_bytes = bytes;
        }

        if (drain.m_elapsed_s >= target_s || drain.m_still_running == 0) {
            break;
        }
        curl_multi_poll(multi.get(), nullptr, 0, MULTI_POLL_TIMEOUT_MS, nullptr);
    }

    detach_all_handles(multi.get(), streams, probe);

    const std::uint64_t final_bytes = total_bytes_fn();
    const double final_elapsed_s = std::chrono::duration<double>(Clock::now() - start).count();
    if (final_bytes == 0 && drain.m_first_error) {
        return std::unexpected(AppError{
            .m_kind = ErrorKind::Network,
            .m_message = std::format("{} test failed: {}", label, *drain.m_first_error),
        });
    }
    return TransferResultWithLoaded{
        .m_stats = compute_transfer_stats(samples, final_bytes, final_elapsed_s),
        .m_loaded_latency = compute_latency_stats(probe.m_rtts_ms, probe.m_rtts_ms.size()),
    };
}

static auto configure_download_handle(DownloadStreamState& stream,
                                      const SpeedTestConfig& config,
                                      const curl_slist* headers) -> void {
    curl_easy_reset(stream.m_handle.get());
    apply_common_easy_opts(stream.m_handle.get(), config, headers);
    curl_easy_setopt(stream.m_handle.get(), CURLOPT_URL, stream.m_url.c_str());
    curl_easy_setopt(stream.m_handle.get(), CURLOPT_WRITEFUNCTION, discard_download_callback);
    curl_easy_setopt(stream.m_handle.get(), CURLOPT_WRITEDATA, &stream);
    curl_easy_setopt(stream.m_handle.get(), CURLOPT_PRIVATE, &stream);
    curl_easy_setopt(stream.m_handle.get(), CURLOPT_TIMEOUT,
                     static_cast<long>(config.m_phase_duration.count() + TRANSFER_TIMEOUT_MARGIN_SECONDS));
}

[[nodiscard]] static auto measure_download(const SpeedTestConfig& config,
                                           const EmitFn& emit,
                                           const std::stop_token& stop_token) -> Result<TransferResultWithLoaded> {
    const CurlSlist headers = append_custom_headers({}, config.m_headers);
    return run_multi_transfer<DownloadStreamState>(
        config, Phase::Download, "Download", emit, stop_token,
        [&config](DownloadStreamState& stream, std::size_t idx) -> void {
            stream.m_base_url = stream_base_url(config, idx);
            stream.m_chunk_size = config.m_download_chunk_bytes;
            stream.m_url = std::format("{}/__down?bytes={}", stream.m_base_url, stream.m_chunk_size);
        },
        [&config, &headers](DownloadStreamState& stream) -> void {
            configure_download_handle(stream, config, headers.get());
        },
        [&config](DownloadStreamState& stream, double total_mbps) -> void {
            const double per_stream = total_mbps / static_cast<double>(std::max<std::size_t>(1, config.m_stream_count));
            stream.m_chunk_size = adaptive_chunk_bytes(per_stream, ADAPTIVE_CHUNK_TARGET_S,
                                                       ChunkBounds{
                                                           .m_default_bytes = config.m_download_chunk_bytes,
                                                           .m_min_bytes = MIN_CHUNK_BYTES,
                                                           .m_max_bytes = MAX_DOWNLOAD_CHUNK_BYTES,
                                                       });
            stream.m_url = std::format("{}/__down?bytes={}", stream.m_base_url, stream.m_chunk_size);
        },
        [](const DownloadStreamState& stream) noexcept -> std::uint64_t { return stream.m_bytes; },
        [](const TransferSample& sample, double progress) noexcept -> Msg {
            return DownloadProgressedMsg{.m_sample = sample, .m_progress = progress};
        });
}

static auto configure_upload_handle(UploadStreamState& stream, const SpeedTestConfig& config, const curl_slist* headers)
    -> void {
    stream.m_chunk_remaining = stream.m_chunk_size;
    curl_easy_reset(stream.m_handle.get());
    apply_common_easy_opts(stream.m_handle.get(), config, headers);
    curl_easy_setopt(stream.m_handle.get(), CURLOPT_URL, stream.m_url.c_str());
    curl_easy_setopt(stream.m_handle.get(), CURLOPT_POST, 1L);
    curl_easy_setopt(stream.m_handle.get(), CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(stream.m_chunk_size));
    curl_easy_setopt(stream.m_handle.get(), CURLOPT_READFUNCTION, upload_read_callback);
    curl_easy_setopt(stream.m_handle.get(), CURLOPT_READDATA, &stream);
    curl_easy_setopt(stream.m_handle.get(), CURLOPT_WRITEFUNCTION, ignore_body_callback);
    curl_easy_setopt(stream.m_handle.get(), CURLOPT_PRIVATE, &stream);
    curl_easy_setopt(stream.m_handle.get(), CURLOPT_TIMEOUT,
                     static_cast<long>(config.m_phase_duration.count() + TRANSFER_TIMEOUT_MARGIN_SECONDS));
}

[[nodiscard]] static auto measure_upload(const SpeedTestConfig& config,
                                         const EmitFn& emit,
                                         const std::stop_token& stop_token) -> Result<TransferResultWithLoaded> {
    CurlSlist headers{curl_slist_append(nullptr, "Content-Type: application/octet-stream")};
    headers.reset(curl_slist_append(headers.release(), "Expect:"));
    headers = append_custom_headers(std::move(headers), config.m_headers);

    return run_multi_transfer<UploadStreamState>(
        config, Phase::Upload, "Upload", emit, stop_token,
        [&config](UploadStreamState& stream, std::size_t idx) -> void {
            stream.m_base_url = stream_base_url(config, idx);
            stream.m_chunk_size = config.m_upload_chunk_bytes;
            stream.m_url = std::format("{}/__up?bytes={}", stream.m_base_url, stream.m_chunk_size);
        },
        [&config, &headers](UploadStreamState& stream) -> void {
            configure_upload_handle(stream, config, headers.get());
        },
        [&config](UploadStreamState& stream, double total_mbps) -> void {
            const double per_stream = total_mbps / static_cast<double>(std::max<std::size_t>(1, config.m_stream_count));
            stream.m_chunk_size = adaptive_chunk_bytes(per_stream, ADAPTIVE_CHUNK_TARGET_S,
                                                       ChunkBounds{
                                                           .m_default_bytes = config.m_upload_chunk_bytes,
                                                           .m_min_bytes = MIN_CHUNK_BYTES,
                                                           .m_max_bytes = MAX_UPLOAD_CHUNK_BYTES,
                                                       });
            stream.m_url = std::format("{}/__up?bytes={}", stream.m_base_url, stream.m_chunk_size);
        },
        [](const UploadStreamState& stream) noexcept -> std::uint64_t { return stream.m_sent_total; },
        [](const TransferSample& sample, double progress) noexcept -> Msg {
            return UploadProgressedMsg{.m_sample = sample, .m_progress = progress};
        });
}

CurlGlobalGuard::CurlGlobalGuard() {
    curl_global_init(CURL_GLOBAL_DEFAULT); // NOLINT(bugprone-signed-bitwise)
}

CurlGlobalGuard::~CurlGlobalGuard() {
    curl_global_cleanup();
}

auto run_speedtest(const SpeedTestConfig& config, const EmitFn& emit, const std::stop_token& stop_token)
    -> Result<TestResult> {
    emit(PhaseChangedMsg{.m_phase = Phase::Metadata});
    Metadata meta = fetch_metadata(config, stop_token);
    if (stop_token.stop_requested()) {
        return std::unexpected(AppError{.m_kind = ErrorKind::Cancelled, .m_message = "Cancelled"});
    }
    emit(MetadataReceivedMsg{.m_metadata = meta});

    std::optional<LatencyStats> latency{};
    if (config.m_run_latency) {
        const auto lat_res = measure_latency(config, meta, emit, stop_token);
        if (!lat_res) {
            return std::unexpected(lat_res.error());
        }
        latency = *lat_res;
    }

    std::optional<TransferStats> download{};
    std::optional<LatencyStats> dl_loaded{};
    if (config.m_run_download) {
        const auto dl_res = measure_download(config, emit, stop_token);
        if (!dl_res) {
            return std::unexpected(dl_res.error());
        }
        download = dl_res->m_stats;
        dl_loaded = dl_res->m_loaded_latency;
    }

    std::optional<TransferStats> upload{};
    std::optional<LatencyStats> ul_loaded{};
    if (config.m_run_upload) {
        const auto ul_res = measure_upload(config, emit, stop_token);
        if (!ul_res) {
            return std::unexpected(ul_res.error());
        }
        upload = ul_res->m_stats;
        ul_loaded = ul_res->m_loaded_latency;
    }

    TestResult result{
        .m_metadata = meta,
        .m_latency = latency,
        .m_download_loaded_latency = dl_loaded,
        .m_upload_loaded_latency = ul_loaded,
        .m_download = download,
        .m_upload = upload,
        .m_endpoint = config.m_endpoint,
        .m_streams = config.m_stream_count,
        .m_timestamp_utc = format_utc_now(),
    };
    emit(TestFinishedMsg{.m_result = result});
    return result;
}

} // namespace speedtest
