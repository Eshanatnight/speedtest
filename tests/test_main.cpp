#include "domain.hpp"
#include "metrics.hpp"
#include "parse.hpp"
#include "state.hpp"
#include "view.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <ftxui/dom/node.hpp>
#include <ftxui/screen/screen.hpp>

#include <cmath>
#include <string>
#include <string_view>
#include <vector>

using Catch::Approx;
using namespace speedtest;

namespace {

Metadata make_metadata(std::string ip = {},
                       std::string isp = {},
                       std::string city = {},
                       std::string region = {},
                       std::string country = {},
                       std::string colo = {}) {
    return Metadata{
        .m_ip = std::move(ip),
        .m_isp = std::move(isp),
        .m_city = std::move(city),
        .m_region = std::move(region),
        .m_country = std::move(country),
        .m_colo = std::move(colo),
    };
}

} // namespace

// Compile-time checks for constexpr core functions
static_assert(compute_mbps(1'000'000, 1.0) == 8.0);
static_assert(compute_mbps(125'000, 0.0) == 0.0);
static_assert(phase_label(Phase::Download) == "Testing download");

TEST_CASE("parse_cli handles defaults, modes, and quick overrides", "[parse]") {
    const auto def = parse_cli(std::vector<std::string_view>{});
    REQUIRE(def.has_value());
    CHECK(def->m_mode == OutputMode::Cli);
    CHECK(def->m_config.m_ping_count == 10);
    CHECK(def->m_config.m_stream_count == 4);
    CHECK(def->m_config.m_phase_duration.count() == 8);

    const std::vector<std::string_view> tui_args{"--tui", "--quick",    "--pings",
                                                 "7",     "--endpoint", "https://example.com//"};
    const auto tui = parse_cli(tui_args);
    REQUIRE(tui.has_value());
    CHECK(tui->m_mode == OutputMode::Tui);
    CHECK(tui->m_config.m_ping_count == 7);
    CHECK(tui->m_config.m_stream_count == 2);
    CHECK(tui->m_config.m_phase_duration.count() == 4);
    CHECK(tui->m_config.m_endpoint == "https://example.com");

    const std::vector<std::string_view> json_args{"--json", "--no-color"};
    const auto json = parse_cli(json_args);
    REQUIRE(json.has_value());
    CHECK(json->m_mode == OutputMode::Json);
    CHECK(json->m_color == ColorPolicy::Never);

    CHECK(parse_cli(std::vector<std::string_view>{"--help"})->m_mode == OutputMode::Help);
    CHECK(parse_cli(std::vector<std::string_view>{"-v"})->m_mode == OutputMode::Version);
}

TEST_CASE("parse_cli rejects invalid options and values", "[parse]") {
    CHECK_FALSE(parse_cli(std::vector<std::string_view>{"--tui", "--json"}).has_value());
    CHECK_FALSE(parse_cli(std::vector<std::string_view>{"--pings", "0"}).has_value());
    CHECK_FALSE(parse_cli(std::vector<std::string_view>{"--pings", "99"}).has_value());
    CHECK_FALSE(parse_cli(std::vector<std::string_view>{"--pings", "abc"}).has_value());
    CHECK_FALSE(parse_cli(std::vector<std::string_view>{"--streams"}).has_value());
    CHECK_FALSE(parse_cli(std::vector<std::string_view>{"--streams", "9"}).has_value());
    CHECK_FALSE(parse_cli(std::vector<std::string_view>{"--duration", "61"}).has_value());
    CHECK_FALSE(parse_cli(std::vector<std::string_view>{"--endpoint", "ftp://example.com"}).has_value());
    CHECK_FALSE(parse_cli(std::vector<std::string_view>{"--endpoint", "https://"}).has_value());
    CHECK_FALSE(parse_cli(std::vector<std::string_view>{"--endpoint", "https://bad host.test"}).has_value());
    CHECK_FALSE(parse_cli(std::vector<std::string_view>{"--wat"}).has_value());
}

TEST_CASE("metadata and server-timing parsers extract fields safely", "[parse]") {
    constexpr std::string_view TRACE = "fl=123f\n"
                                       "ip=203.0.113.42\n"
                                       "colo=BOM\n"
                                       "loc=IN\n";
    const auto trace = parse_trace(TRACE);
    CHECK(trace.m_ip == "203.0.113.42");
    CHECK(trace.m_colo == "BOM");
    CHECK(trace.m_country == "IN");

    constexpr std::string_view META = R"json({
        "clientIp": "198.51.100.7",
        "asOrganization": "Example \"Fiber\" ISP",
        "city": "Bengaluru",
        "region": "Karnataka",
        "country": "IN",
        "colo": "BLR"
    })json";
    const auto json_meta = parse_meta_json(META);
    CHECK(json_meta.m_ip == "198.51.100.7");
    CHECK(json_meta.m_isp == "Example \"Fiber\" ISP");
    CHECK(json_meta.m_city == "Bengaluru");

    const auto merged = merge_metadata(make_metadata({}, {}, "Mumbai"), trace);
    CHECK(merged.m_city == "Mumbai");
    CHECK(merged.m_ip == "203.0.113.42");
    CHECK(merged.m_colo == "BOM");

    const auto dur = parse_server_timing_ms("server-timing: cfRequestDuration;dur=14.25, other;dur=9.0\r\n");
    REQUIRE(dur.has_value());
    CHECK(*dur == Approx(14.25));
    CHECK_FALSE(parse_server_timing_ms("server-timing: other;dur=5.0\r\n").has_value());
    CHECK_FALSE(parse_server_timing_ms("server-timing: cfRequestDuration;dur=-1.0\r\n").has_value());
}

TEST_CASE("compute_latency_stats computes summary, jitter, and loss", "[metrics]") {
    CHECK_FALSE(compute_latency_stats({}, 5).has_value());
    CHECK_FALSE(compute_latency_stats(std::vector<double>{-1.0, std::nan("")}, 2).has_value());

    const std::vector<double> rtts{10.0, 20.0, 15.0, 25.0};
    const auto stats = compute_latency_stats(rtts, 5);
    REQUIRE(stats.has_value());
    CHECK(stats->m_min_ms == Approx(10.0));
    CHECK(stats->m_max_ms == Approx(25.0));
    CHECK(stats->m_avg_ms == Approx(17.5));
    CHECK(stats->m_median_ms == Approx(17.5));
    CHECK(stats->m_jitter_ms == Approx(25.0 / 3.0));
    CHECK(stats->m_sent == 5);
    CHECK(stats->m_received == 4);
    CHECK(stats->m_packet_loss_pct == Approx(20.0));
}

TEST_CASE("transfer statistics exclude warmup and resample sparklines", "[metrics]") {
    const std::vector<TransferSample> samples{
        {.m_elapsed_s = 0.5, .m_bytes = 500'000, .m_mbps = 8.0},
        {.m_elapsed_s = 2.0, .m_bytes = 12'500'000, .m_mbps = 64.0},
        {.m_elapsed_s = 4.0, .m_bytes = 37'500'000, .m_mbps = 100.0},
    };
    const auto stats = compute_transfer_stats(samples, 37'500'000, 4.0);
    CHECK(stats.m_mbps == Approx(100.0));
    CHECK(stats.m_peak_mbps == Approx(100.0));

    const auto empty = compute_transfer_stats({}, 1'000'000, 2.0);
    CHECK(empty.m_mbps == Approx(4.0));

    const auto rs = resample_sparkline(std::vector<double>{10.0, 20.0, 30.0, 40.0}, 2);
    REQUIRE(rs.size() == 2);
    CHECK(rs[0] == Approx(15.0));
    CHECK(rs[1] == Approx(35.0));
    CHECK(resample_sparkline({}, 8).empty());
}

TEST_CASE("formatting and JSON serialization handle units and escaping", "[metrics]") {
    CHECK(format_speed(0.5) == "500 Kbps");
    CHECK(format_speed(84.25) == "84.25 Mbps");
    CHECK(format_speed(1250.0) == "1.25 Gbps");
    CHECK(format_bytes(512) == "512 B");
    CHECK(format_bytes(2048) == "2.0 KiB");
    CHECK(json_escape("a\"b\\c\n") == "a\\\"b\\\\c\\n");

    const TestResult res{
        .m_metadata = make_metadata("203.0.113.1", "Test ISP", "Pune", "", "IN", "BOM"),
        .m_latency =
            LatencyStats{
                .m_min_ms = 5.0,
                .m_avg_ms = 8.0,
                .m_median_ms = 7.5,
                .m_p95_ms = 11.0,
                .m_max_ms = 12.0,
                .m_jitter_ms = 1.5,
                .m_sent = 10,
                .m_received = 10,
                .m_packet_loss_pct = 0.0,
            },
        .m_download = TransferStats{.m_mbps = 250.5, .m_peak_mbps = 280.0, .m_bytes = 100'000'000, .m_elapsed_s = 4.0},
        .m_upload = TransferStats{.m_mbps = 95.25, .m_peak_mbps = 110.0, .m_bytes = 40'000'000, .m_elapsed_s = 4.0},
        .m_endpoint = "https://speed.cloudflare.com",
        .m_streams = 4,
    };

    const auto json = format_json_result(res);
    CHECK(json.contains("\"mbps\":250.50"));
    CHECK(json.contains("\"mbps\":95.25"));
    CHECK(json.contains("\"colo\": \"BOM\""));

    const auto summary = format_cli_summary(res, false);
    CHECK(summary.contains("250.50 Mbps"));
    CHECK(summary.contains("95.25 Mbps"));
    CHECK_FALSE(summary.contains("\x1b["));
}

TEST_CASE("Elm update transitions model deterministically", "[state]") {
    auto cfg = SpeedTestConfig{};
    cfg.m_ping_count = 4;
    cfg.m_stream_count = 2;
    auto m = initial_model(cfg, TerminalSize{.m_cols = 80, .m_rows = 24}, false);
    CHECK(m.m_phase == Phase::Idle);

    m = update(std::move(m), PhaseChangedMsg{.m_phase = Phase::Metadata});
    m = update(std::move(m), MetadataReceivedMsg{.m_metadata = make_metadata("192.0.2.1", "", "", "", "", "DEL")});
    m = update(std::move(m), PhaseChangedMsg{.m_phase = Phase::Ping});
    m = update(std::move(m), PingSampledMsg{.m_rtt_ms = 12.0, .m_sequence = 1, .m_total = 4});
    m = update(std::move(m), PingSampledMsg{.m_rtt_ms = std::nullopt, .m_sequence = 2, .m_total = 4});
    REQUIRE(m.m_latency.has_value());
    CHECK(m.m_latency->m_packet_loss_pct == Approx(50.0));

    m = update(std::move(m), DownloadProgressedMsg{
                                 .m_sample = {.m_elapsed_s = 1.0, .m_bytes = 12'500'000, .m_mbps = 100.0},
                                 .m_progress = 0.5,
                             });
    CHECK(m.m_phase == Phase::Download);
    CHECK(m.m_download_progress == Approx(0.5));

    m = update(std::move(m), UploadProgressedMsg{
                                 .m_sample = {.m_elapsed_s = 1.0, .m_bytes = 6'250'000, .m_mbps = 50.0},
                                 .m_progress = 0.25,
                             });
    CHECK(m.m_phase == Phase::Upload);

    m = update(std::move(m), RestartRequestedMsg{});
    CHECK(m.m_should_restart);
    CHECK(m.m_run_id == 2);
    CHECK(m.m_download_samples.empty());
    CHECK(m.m_ping_samples_ms.empty());

    m = update(std::move(m), TestFailedMsg{.m_error = {.m_kind = ErrorKind::Network, .m_message = "offline"}});
    CHECK(m.m_phase == Phase::Failed);
    CHECK(m.m_error.has_value());

    m = update(std::move(m), QuitRequestedMsg{});
    CHECK(m.m_should_quit);
}

TEST_CASE("FTXUI render_tui outputs expected sections and error banner", "[view]") {
    auto m = initial_model(SpeedTestConfig{}, TerminalSize{.m_cols = 96, .m_rows = 30}, false);
    m = update(std::move(m),
               MetadataReceivedMsg{.m_metadata = make_metadata("203.0.113.9", "FastNet", "Delhi", "", "IN", "DEL")});
    m = update(std::move(m), PingSampledMsg{.m_rtt_ms = 11.5, .m_sequence = 1, .m_total = 10});
    m = update(std::move(m), DownloadProgressedMsg{
                                 .m_sample = {.m_elapsed_s = 1.0, .m_bytes = 12'000'000, .m_mbps = 96.0},
                                 .m_progress = 0.5,
                             });
    m = update(std::move(m), UploadProgressedMsg{
                                 .m_sample = {.m_elapsed_s = 1.0, .m_bytes = 5'000'000, .m_mbps = 40.0},
                                 .m_progress = 0.5,
                             });
    m = update(std::move(m), TestFailedMsg{.m_error = {.m_kind = ErrorKind::Network, .m_message = "sample error"}});

    auto doc = render_tui(m);
    auto screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(80), ftxui::Dimension::Fixed(24));
    ftxui::Render(screen, doc);
    const std::string output = screen.ToString();

    INFO(output);
    CHECK(output.contains("speedtest"));
    CHECK(output.contains("FastNet"));
    CHECK(output.contains("LATENCY"));
    CHECK(output.contains("DOWNLOAD"));
    CHECK(output.contains("UPLOAD"));
    CHECK(output.contains("sample error"));

    m.m_phase = Phase::Download;
    CHECK(render_cli_progress(m).contains("Download"));
}
