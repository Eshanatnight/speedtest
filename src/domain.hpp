#pragma once

#include <chrono>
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

enum class OutputMode : std::uint8_t {
    Cli,
    Tui,
    Json,
    Help,
    Version,
};

enum class ColorPolicy : std::uint8_t {
    Auto,
    Always,
    Never,
};

struct SpeedTestConfig {
    std::string m_endpoint{DEFAULT_ENDPOINT};
    std::size_t m_ping_count = 10;
    std::size_t m_stream_count = 4;
    std::chrono::seconds m_phase_duration{8};
    std::size_t m_upload_chunk_bytes = 8UZ * 1024UZ * 1024UZ;
    std::size_t m_download_chunk_bytes = 50UZ * 1024UZ * 1024UZ;
    std::size_t m_connect_timeout_s = 10;
};

struct CliOptions {
    OutputMode m_mode = OutputMode::Cli;
    ColorPolicy m_color = ColorPolicy::Auto;
    bool m_quick = false;
    SpeedTestConfig m_config{};
};

struct TerminalSize {
    std::size_t m_cols = 80;
    std::size_t m_rows = 24;

    friend constexpr bool operator==(const TerminalSize&, const TerminalSize&) noexcept = default;
};

struct Metadata {
    std::string m_ip;
    std::string m_isp;
    std::string m_city;
    std::string m_region;
    std::string m_country;
    std::string m_colo;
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

struct TestResult {
    Metadata m_metadata{};
    std::optional<LatencyStats> m_latency{};
    std::optional<TransferStats> m_download{};
    std::optional<TransferStats> m_upload{};
    std::string m_endpoint;
    std::size_t m_streams = 0;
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

struct QuitRequestedMsg {};

using Msg = std::variant<PhaseChangedMsg,
                         MetadataReceivedMsg,
                         PingSampledMsg,
                         DownloadProgressedMsg,
                         UploadProgressedMsg,
                         TestFinishedMsg,
                         TestFailedMsg,
                         TestCancelledMsg,
                         TickMsg,
                         ResizedMsg,
                         RestartRequestedMsg,
                         QuitRequestedMsg>;

struct Model {
    SpeedTestConfig m_config{};
    TerminalSize m_terminal{};
    bool m_use_color = true;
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

[[nodiscard]] constexpr std::string_view phase_label(Phase phase) noexcept {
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
