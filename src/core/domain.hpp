#ifndef DOMAIN_HPP
#define DOMAIN_HPP

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace speedtest {

inline constexpr std::string_view VERSION = "0.1.0";
inline constexpr std::string_view DEFAULT_ENDPOINT = "https://speed.cloudflare.com";
inline constexpr std::size_t MAX_HISTORY_SAMPLES = 240;
inline constexpr std::size_t DEFAULT_PING_COUNT = 10;
inline constexpr std::size_t DEFAULT_STREAM_COUNT = 4;
inline constexpr std::size_t DEFAULT_PHASE_DURATION_SECONDS = 8;
inline constexpr std::size_t BYTES_PER_KIB = 1024UZ;
inline constexpr std::size_t BYTES_PER_MIB = BYTES_PER_KIB * BYTES_PER_KIB;
inline constexpr std::size_t DEFAULT_UPLOAD_CHUNK_MIB = 8UZ;
inline constexpr std::size_t DEFAULT_DOWNLOAD_CHUNK_MIB = 50UZ;
inline constexpr std::size_t DEFAULT_CONNECT_TIMEOUT_SECONDS = 10;
inline constexpr std::size_t DEFAULT_TERMINAL_COLS = 80;
inline constexpr std::size_t DEFAULT_TERMINAL_ROWS = 24;

template <class... Ts> struct Overloaded : Ts... {
    using Ts::operator()...;
};

enum class ErrorKind : std::uint8_t {
    InvalidArgument,
    Network,
    Terminal,
    Cancelled,
    Internal,
};

struct AppError {
    ErrorKind m_kind = ErrorKind::Internal;
    std::string m_message;
};

template <class T> using Result = std::expected<T, AppError>;

enum class IpVersion : std::uint8_t {
    Auto,
    V4,
    V6,
};

enum class BackendKind : std::uint8_t {
    Cloudflare,
    LibreSpeed,
    Generic,
};

struct SpeedTestConfig {
    std::string m_endpoint{DEFAULT_ENDPOINT};
    std::size_t m_ping_count = DEFAULT_PING_COUNT;
    std::size_t m_stream_count = DEFAULT_STREAM_COUNT;
    std::chrono::seconds m_phase_duration{DEFAULT_PHASE_DURATION_SECONDS};
    std::size_t m_upload_chunk_bytes = DEFAULT_UPLOAD_CHUNK_MIB * BYTES_PER_MIB;
    std::size_t m_download_chunk_bytes = DEFAULT_DOWNLOAD_CHUNK_MIB * BYTES_PER_MIB;
    std::size_t m_connect_timeout_s = DEFAULT_CONNECT_TIMEOUT_SECONDS;
    IpVersion m_ip_version = IpVersion::Auto;
    BackendKind m_backend = BackendKind::Cloudflare;
    bool m_run_latency = true;
    bool m_run_download = true;
    bool m_run_upload = true;
    std::string m_proxy{};
    std::string m_interface{};
    std::vector<std::string> m_headers{};
};

struct TerminalSize {
    std::size_t m_cols = DEFAULT_TERMINAL_COLS;
    std::size_t m_rows = DEFAULT_TERMINAL_ROWS;

    friend constexpr auto operator==(const TerminalSize&, const TerminalSize&) noexcept -> bool = default;
};

struct Metadata {
    std::string m_ip;
    std::string m_isp;
    std::string m_city;
    std::string m_region;
    std::string m_country;
    std::string m_colo;
    std::string m_server_ip;
    std::string m_http_version;
    double m_dns_ms = 0.0;
    double m_tcp_connect_ms = 0.0;
    double m_tls_handshake_ms = 0.0;
};

struct TransferSample {
    double m_elapsed_s = 0.0;
    std::uint64_t m_bytes = 0;
    double m_mbps = 0.0;
};

struct LatencyStats {
    double m_min_ms = 0.0;
    double m_avg_ms = 0.0;
    double m_median_ms = 0.0;
    double m_p95_ms = 0.0;
    double m_max_ms = 0.0;
    double m_jitter_ms = 0.0;
    std::size_t m_sent = 0;
    std::size_t m_received = 0;
    double m_packet_loss_pct = 0.0;
};

struct TransferStats {
    double m_mbps = 0.0;
    double m_peak_mbps = 0.0;
    std::uint64_t m_bytes = 0;
    double m_elapsed_s = 0.0;
};

enum class SpeedUnit : std::uint8_t {
    Auto,
    Mbps,
    MBps,
};

struct TestResult {
    Metadata m_metadata{};
    std::optional<LatencyStats> m_latency{};
    std::optional<LatencyStats> m_download_loaded_latency{};
    std::optional<LatencyStats> m_upload_loaded_latency{};
    std::optional<TransferStats> m_download{};
    std::optional<TransferStats> m_upload{};
    std::string m_endpoint;
    std::size_t m_streams = 0;
    std::string m_timestamp_utc{};
};

enum class Phase : std::uint8_t {
    Idle,
    Metadata,
    Ping,
    Download,
    Upload,
    Complete,
    Failed,
    Cancelled,
};

struct PhaseChangedMsg {
    Phase m_phase = Phase::Idle;
};

struct MetadataReceivedMsg {
    Metadata m_metadata{};
};

struct PingSampledMsg {
    std::optional<double> m_rtt_ms{};
    std::size_t m_sequence = 0;
    std::size_t m_total = 0;
};

struct LoadedLatencyMsg {
    Phase m_phase = Phase::Download;
    double m_rtt_ms = 0.0;
};

struct DownloadProgressedMsg {
    TransferSample m_sample{};
    double m_progress = 0.0;
};

struct UploadProgressedMsg {
    TransferSample m_sample{};
    double m_progress = 0.0;
};

struct TestFinishedMsg {
    TestResult m_result{};
};

struct TestFailedMsg {
    AppError m_error{};
};

struct TestCancelledMsg {};

struct TickMsg {
    std::size_t m_frame = 0;
};

struct ResizedMsg {
    TerminalSize m_size{};
};

struct RestartRequestedMsg {};

enum class GraphMode : std::uint8_t {
    Split,
    Overlay,
};

struct HistoryRow {
    std::string m_timestamp;
    std::string m_colo;
    std::string m_grade;
    std::string m_bloat_grade;
    double m_ping_avg_ms = 0.0;
    double m_download_mbps = 0.0;
    double m_upload_mbps = 0.0;
};

struct ToggleGraphModeMsg {};

struct ToggleHistoryMsg {};

struct HistoryLoadedMsg {
    std::vector<HistoryRow> m_rows{};
};

struct QuitRequestedMsg {};

using Msg = std::variant<PhaseChangedMsg,
                         MetadataReceivedMsg,
                         PingSampledMsg,
                         LoadedLatencyMsg,
                         DownloadProgressedMsg,
                         UploadProgressedMsg,
                         TestFinishedMsg,
                         TestFailedMsg,
                         TestCancelledMsg,
                         TickMsg,
                         ResizedMsg,
                         RestartRequestedMsg,
                         ToggleGraphModeMsg,
                         ToggleHistoryMsg,
                         HistoryLoadedMsg,
                         QuitRequestedMsg>;

struct Model {
    SpeedTestConfig m_config{};
    TerminalSize m_terminal{};
    bool m_use_color = true;
    GraphMode m_graph_mode = GraphMode::Split;
    bool m_show_history = false;
    std::vector<HistoryRow> m_history_rows{};
    Phase m_phase = Phase::Idle;
    std::size_t m_run_id = 1;
    std::size_t m_frame = 0;
    bool m_should_quit = false;
    bool m_should_restart = false;

    Metadata m_metadata{};

    std::size_t m_pings_sent = 0;
    std::size_t m_pings_total = 0;
    std::vector<double> m_ping_samples_ms{};
    std::optional<LatencyStats> m_latency{};
    std::vector<double> m_dl_loaded_rtts_ms{};
    std::optional<LatencyStats> m_dl_loaded_latency{};
    std::vector<double> m_ul_loaded_rtts_ms{};
    std::optional<LatencyStats> m_ul_loaded_latency{};

    double m_download_progress = 0.0;
    double m_download_current_mbps = 0.0;
    std::uint64_t m_download_bytes = 0;
    double m_download_elapsed_s = 0.0;
    std::vector<TransferSample> m_download_samples{};
    std::optional<TransferStats> m_download{};

    double m_upload_progress = 0.0;
    double m_upload_current_mbps = 0.0;
    std::uint64_t m_upload_bytes = 0;
    double m_upload_elapsed_s = 0.0;
    std::vector<TransferSample> m_upload_samples{};
    std::optional<TransferStats> m_upload{};

    std::optional<AppError> m_error{};
};

[[nodiscard]] constexpr auto phase_label(Phase phase) noexcept -> std::string_view {
    switch (phase) {
        case Phase::Idle: return "Ready";
        case Phase::Metadata: return "Discovering server";
        case Phase::Ping: return "Measuring latency";
        case Phase::Download: return "Testing download";
        case Phase::Upload: return "Testing upload";
        case Phase::Complete: return "Complete";
        case Phase::Failed: return "Failed";
        case Phase::Cancelled: return "Cancelled";
    }
    std::unreachable();
}

} // namespace speedtest

#endif // DOMAIN_HPP
