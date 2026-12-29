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
    std::string m_url;
    CurlEasy m_handle;
};

struct UploadStreamState {
    std::uint64_t m_sent_total = 0;
    std::size_t m_chunk_remaining = 0;
    std::size_t m_chunk_size = 0;
    std::string m_url;
    CurlEasy m_handle;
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

static auto apply_common_easy_opts(CURL* easy, const SpeedTestConfig& config) -> void {
    curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(easy, CURLOPT_MAXREDIRS, MAX_REDIRECTS);
    curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT, static_cast<long>(config.m_connect_timeout_s));
    curl_easy_setopt(easy, CURLOPT_USERAGENT, "speedtest-cpp23/0.1.0");
    curl_easy_setopt(easy, CURLOPT_TCP_NODELAY, 1L);
    curl_easy_setopt(easy, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(easy, CURLOPT_SSL_VERIFYHOST, 2L);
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
    ResponseBuffer buf{};
    apply_common_easy_opts(easy.get(), config);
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

[[nodiscard]] static auto measure_latency(const SpeedTestConfig& config,
                                          const EmitFn& emit,
                                          const std::stop_token& stop_token) -> Result<std::optional<LatencyStats>> {
    emit(PhaseChangedMsg{.m_phase = Phase::Ping});

    const CurlEasy easy{curl_easy_init()};
    if (!easy) {
        return std::unexpected(AppError{.m_kind = ErrorKind::Network, .m_message = "Failed to initialize CURL handle"});
    }
    const std::string ping_url = config.m_endpoint + "/__down?bytes=0";
    apply_common_easy_opts(easy.get(), config);
    curl_easy_setopt(easy.get(), CURLOPT_URL, ping_url.c_str());
    curl_easy_setopt(easy.get(), CURLOPT_TIMEOUT, PING_TIMEOUT_SECONDS);
    curl_easy_setopt(easy.get(), CURLOPT_WRITEFUNCTION, ignore_body_callback);

    // Warm up TCP/TLS connection so subsequent keep-alive probes measure RTT cleanly.
    HeaderTimingState warmup_timing{};
    curl_easy_setopt(easy.get(), CURLOPT_HEADERFUNCTION, header_timing_callback);
    curl_easy_setopt(easy.get(), CURLOPT_HEADERDATA, &warmup_timing);
    [[maybe_unused]] const CURLcode warmup_rc = curl_easy_perform(easy.get());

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

static auto configure_download_handle(DownloadStreamState& stream, const SpeedTestConfig& config) -> void {
    curl_easy_reset(stream.m_handle.get());
    apply_common_easy_opts(stream.m_handle.get(), config);
    curl_easy_setopt(stream.m_handle.get(), CURLOPT_URL, stream.m_url.c_str());
    curl_easy_setopt(stream.m_handle.get(), CURLOPT_WRITEFUNCTION, discard_download_callback);
    curl_easy_setopt(stream.m_handle.get(), CURLOPT_WRITEDATA, &stream);
    curl_easy_setopt(stream.m_handle.get(), CURLOPT_PRIVATE, &stream);
    curl_easy_setopt(stream.m_handle.get(), CURLOPT_TIMEOUT,
                     static_cast<long>(config.m_phase_duration.count() + TRANSFER_TIMEOUT_MARGIN_SECONDS));
}

static auto drain_completed_downloads(CURLM* multi,
                                      const SpeedTestConfig& config,
                                      double elapsed_s,
                                      double target_s,
                                      int& still_running,
                                      std::optional<std::string>& first_error) -> void {
    const CURLMsg* msg = nullptr;
    int msgs_left = 0;
    while ((msg = curl_multi_info_read(multi, &msgs_left)) != nullptr) {
        if (msg->msg != CURLMSG_DONE) {
            continue;
        }
        void* raw_ptr = nullptr;
        curl_easy_getinfo(msg->easy_handle, CURLINFO_PRIVATE, &raw_ptr);
        auto* stream = static_cast<DownloadStreamState*>(raw_ptr);
        if (msg->data.result != CURLE_OK && !first_error) {
            first_error = curl_easy_strerror(msg->data.result);
        }
        curl_multi_remove_handle(multi, msg->easy_handle);
        if (elapsed_s < target_s && stream != nullptr && msg->data.result == CURLE_OK) {
            configure_download_handle(*stream, config);
            curl_multi_add_handle(multi, stream->m_handle.get());
            still_running = 1;
        }
    }
}

[[nodiscard]] static auto measure_download(const SpeedTestConfig& config,
                                           const EmitFn& emit,
                                           const std::stop_token& stop_token) -> Result<TransferStats> {
    emit(PhaseChangedMsg{.m_phase = Phase::Download});

    const CurlMulti multi{curl_multi_init()};
    if (!multi) {
        return std::unexpected(
            AppError{.m_kind = ErrorKind::Network, .m_message = "Failed to initialize CURL multi handle"});
    }

    std::vector<std::unique_ptr<DownloadStreamState>> streams;
    streams.reserve(config.m_stream_count);
    for (std::size_t idx = 0; idx < config.m_stream_count; ++idx) {
        auto stream = std::make_unique<DownloadStreamState>();
        stream->m_handle.reset(curl_easy_init());
        if (!stream->m_handle) {
            return std::unexpected(
                AppError{.m_kind = ErrorKind::Network, .m_message = "Failed to initialize download handle"});
        }
        stream->m_url = std::format("{}/__down?bytes={}", stream_base_url(config, idx), config.m_download_chunk_bytes);
        configure_download_handle(*stream, config);
        curl_multi_add_handle(multi.get(), stream->m_handle.get());
        streams.push_back(std::move(stream));
    }

    const auto total_bytes_fn = [&streams] noexcept -> std::uint64_t {
        std::uint64_t sum = 0;
        for (const auto& stream : streams) {
            sum += stream->m_bytes;
        }
        return sum;
    };

    const auto target_s = static_cast<double>(config.m_phase_duration.count());
    const auto start = Clock::now();
    auto last_sample_time = start;
    std::uint64_t last_sample_bytes = 0;
    std::vector<TransferSample> samples;
    samples.reserve(static_cast<std::size_t>(target_s / SAMPLE_INTERVAL_S) + SAMPLE_RESERVE_SLACK);
    std::optional<std::string> first_error;

    int still_running = 0;
    while (true) {
        if (stop_token.stop_requested()) {
            for (const auto& stream : streams) {
                curl_multi_remove_handle(multi.get(), stream->m_handle.get());
            }
            return std::unexpected(AppError{.m_kind = ErrorKind::Cancelled, .m_message = "Cancelled"});
        }

        const auto multi_code = curl_multi_perform(multi.get(), &still_running);
        if (multi_code != CURLM_OK) {
            first_error = curl_multi_strerror(multi_code);
            break;
        }

        const auto now = Clock::now();
        const double elapsed_s = std::chrono::duration<double>(now - start).count();

        drain_completed_downloads(multi.get(), config, elapsed_s, target_s, still_running, first_error);

        const double delta_t = std::chrono::duration<double>(now - last_sample_time).count();
        if (delta_t >= SAMPLE_INTERVAL_S || elapsed_s >= target_s) {
            const std::uint64_t bytes = total_bytes_fn();
            const double inst_mbps = compute_mbps(bytes - last_sample_bytes, delta_t);
            const TransferSample sample{
                .m_elapsed_s = elapsed_s,
                .m_bytes = bytes,
                .m_mbps = inst_mbps,
            };
            samples.push_back(sample);
            emit(DownloadProgressedMsg{
                .m_sample = sample,
                .m_progress = std::clamp(elapsed_s / target_s, 0.0, 1.0),
            });
            last_sample_time = now;
            last_sample_bytes = bytes;
        }

        if (elapsed_s >= target_s || still_running == 0) {
            break;
        }
        curl_multi_poll(multi.get(), nullptr, 0, MULTI_POLL_TIMEOUT_MS, nullptr);
    }

    for (const auto& stream : streams) {
        curl_multi_remove_handle(multi.get(), stream->m_handle.get());
    }

    const std::uint64_t final_bytes = total_bytes_fn();
    const double final_elapsed_s = std::chrono::duration<double>(Clock::now() - start).count();
    if (final_bytes == 0 && first_error) {
        return std::unexpected(AppError{
            .m_kind = ErrorKind::Network,
            .m_message = std::format("Download test failed: {}", *first_error),
        });
    }
    return compute_transfer_stats(samples, final_bytes, final_elapsed_s);
}

static auto configure_upload_handle(UploadStreamState& stream, const SpeedTestConfig& config, const curl_slist* headers)
    -> void {
    stream.m_chunk_remaining = stream.m_chunk_size;
    curl_easy_reset(stream.m_handle.get());
    apply_common_easy_opts(stream.m_handle.get(), config);
    curl_easy_setopt(stream.m_handle.get(), CURLOPT_URL, stream.m_url.c_str());
    curl_easy_setopt(stream.m_handle.get(), CURLOPT_POST, 1L);
    curl_easy_setopt(stream.m_handle.get(), CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(stream.m_handle.get(), CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(stream.m_chunk_size));
    curl_easy_setopt(stream.m_handle.get(), CURLOPT_READFUNCTION, upload_read_callback);
    curl_easy_setopt(stream.m_handle.get(), CURLOPT_READDATA, &stream);
    curl_easy_setopt(stream.m_handle.get(), CURLOPT_WRITEFUNCTION, ignore_body_callback);
    curl_easy_setopt(stream.m_handle.get(), CURLOPT_PRIVATE, &stream);
    curl_easy_setopt(stream.m_handle.get(), CURLOPT_TIMEOUT,
                     static_cast<long>(config.m_phase_duration.count() + TRANSFER_TIMEOUT_MARGIN_SECONDS));
}

static auto drain_completed_uploads(CURLM* multi,
                                    const SpeedTestConfig& config,
                                    const curl_slist* headers,
                                    double elapsed_s,
                                    double target_s,
                                    int& still_running,
                                    std::optional<std::string>& first_error) -> void {
    const CURLMsg* msg = nullptr;
    int msgs_left = 0;
    while ((msg = curl_multi_info_read(multi, &msgs_left)) != nullptr) {
        if (msg->msg != CURLMSG_DONE) {
            continue;
        }
        void* raw_ptr = nullptr;
        curl_easy_getinfo(msg->easy_handle, CURLINFO_PRIVATE, &raw_ptr);
        auto* stream = static_cast<UploadStreamState*>(raw_ptr);
        if (msg->data.result != CURLE_OK && !first_error) {
            first_error = curl_easy_strerror(msg->data.result);
        }
        curl_multi_remove_handle(multi, msg->easy_handle);
        if (elapsed_s < target_s && stream != nullptr && msg->data.result == CURLE_OK) {
            configure_upload_handle(*stream, config, headers);
            curl_multi_add_handle(multi, stream->m_handle.get());
            still_running = 1;
        }
    }
}

[[nodiscard]] static auto measure_upload(const SpeedTestConfig& config,
                                         const EmitFn& emit,
                                         const std::stop_token& stop_token) -> Result<TransferStats> {
    emit(PhaseChangedMsg{.m_phase = Phase::Upload});

    const CurlMulti multi{curl_multi_init()};
    if (!multi) {
        return std::unexpected(
            AppError{.m_kind = ErrorKind::Network, .m_message = "Failed to initialize CURL multi handle"});
    }

    CurlSlist headers{curl_slist_append(nullptr, "Content-Type: application/octet-stream")};
    headers.reset(curl_slist_append(headers.release(), "Expect:"));

    std::vector<std::unique_ptr<UploadStreamState>> streams;
    streams.reserve(config.m_stream_count);
    for (std::size_t idx = 0; idx < config.m_stream_count; ++idx) {
        auto stream = std::make_unique<UploadStreamState>();
        stream->m_handle.reset(curl_easy_init());
        if (!stream->m_handle) {
            return std::unexpected(
                AppError{.m_kind = ErrorKind::Network, .m_message = "Failed to initialize upload handle"});
        }
        stream->m_chunk_size = config.m_upload_chunk_bytes;
        stream->m_url = std::format("{}/__up?bytes={}", stream_base_url(config, idx), stream->m_chunk_size);
        configure_upload_handle(*stream, config, headers.get());
        curl_multi_add_handle(multi.get(), stream->m_handle.get());
        streams.push_back(std::move(stream));
    }

    const auto total_bytes_fn = [&streams] noexcept -> std::uint64_t {
        std::uint64_t sum = 0;
        for (const auto& stream : streams) {
            sum += stream->m_sent_total;
        }
        return sum;
    };

    const auto target_s = static_cast<double>(config.m_phase_duration.count());
    const auto start = Clock::now();
    auto last_sample_time = start;
    std::uint64_t last_sample_bytes = 0;
    std::vector<TransferSample> samples;
    samples.reserve(static_cast<std::size_t>(target_s / SAMPLE_INTERVAL_S) + SAMPLE_RESERVE_SLACK);
    std::optional<std::string> first_error;

    int still_running = 0;
    while (true) {
        if (stop_token.stop_requested()) {
            for (const auto& stream : streams) {
                curl_multi_remove_handle(multi.get(), stream->m_handle.get());
            }
            return std::unexpected(AppError{.m_kind = ErrorKind::Cancelled, .m_message = "Cancelled"});
        }

        const auto multi_code = curl_multi_perform(multi.get(), &still_running);
        if (multi_code != CURLM_OK) {
            first_error = curl_multi_strerror(multi_code);
            break;
        }

        const auto now = Clock::now();
        const double elapsed_s = std::chrono::duration<double>(now - start).count();

        drain_completed_uploads(multi.get(), config, headers.get(), elapsed_s, target_s, still_running, first_error);

        const double delta_t = std::chrono::duration<double>(now - last_sample_time).count();
        if (delta_t >= SAMPLE_INTERVAL_S || elapsed_s >= target_s) {
            const std::uint64_t bytes = total_bytes_fn();
            const double inst_mbps = compute_mbps(bytes - last_sample_bytes, delta_t);
            const TransferSample sample{
                .m_elapsed_s = elapsed_s,
                .m_bytes = bytes,
                .m_mbps = inst_mbps,
            };
            samples.push_back(sample);
            emit(UploadProgressedMsg{
                .m_sample = sample,
                .m_progress = std::clamp(elapsed_s / target_s, 0.0, 1.0),
            });
            last_sample_time = now;
            last_sample_bytes = bytes;
        }

        if (elapsed_s >= target_s || still_running == 0) {
            break;
        }
        curl_multi_poll(multi.get(), nullptr, 0, MULTI_POLL_TIMEOUT_MS, nullptr);
    }

    for (const auto& stream : streams) {
        curl_multi_remove_handle(multi.get(), stream->m_handle.get());
    }

    const std::uint64_t final_bytes = total_bytes_fn();
    const double final_elapsed_s = std::chrono::duration<double>(Clock::now() - start).count();
    if (final_bytes == 0 && first_error) {
        return std::unexpected(AppError{
            .m_kind = ErrorKind::Network,
            .m_message = std::format("Upload test failed: {}", *first_error),
        });
    }
    return compute_transfer_stats(samples, final_bytes, final_elapsed_s);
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
    const Metadata meta = fetch_metadata(config, stop_token);
    if (stop_token.stop_requested()) {
        return std::unexpected(AppError{.m_kind = ErrorKind::Cancelled, .m_message = "Cancelled"});
    }
    emit(MetadataReceivedMsg{.m_metadata = meta});

    const auto latency = measure_latency(config, emit, stop_token);
    if (!latency) {
        return std::unexpected(latency.error());
    }

    const auto download = measure_download(config, emit, stop_token);
    if (!download) {
        return std::unexpected(download.error());
    }

    const auto upload = measure_upload(config, emit, stop_token);
    if (!upload) {
        return std::unexpected(upload.error());
    }

    TestResult result{
        .m_metadata = meta,
        .m_latency = *latency,
        .m_download = *download,
        .m_upload = *upload,
        .m_endpoint = config.m_endpoint,
        .m_streams = config.m_stream_count,
    };
    emit(TestFinishedMsg{.m_result = result});
    return result;
}

} // namespace speedtest
