#include "cli/cli.hpp"
#include "cli/storage.hpp"
#include "cli/view.hpp"
#include "core/domain.hpp"
#include "core/metrics.hpp"
#include "core/parse.hpp"
#include "core/state.hpp"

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
        .m_server_ip = {},
        .m_http_version = {},
        .m_dns_ms = 0.0,
        .m_tcp_connect_ms = 0.0,
        .m_tls_handshake_ms = 0.0,
    };
}

} // namespace

// Compile-time checks for constexpr core functions
static_assert(compute_mbps(1'000'000, 1.0) == 8.0);
static_assert(compute_mbps(125'000, 0.0) == 0.0);
static_assert(phase_label(Phase::Download) == "Testing download");
static_assert(adaptive_chunk_bytes(0.0, 2.5, ChunkBounds{8'000'000, 1'000'000, 64'000'000}) == 8'000'000);
static_assert(adaptive_chunk_bytes(80.0, 2.5, ChunkBounds{8'000'000, 1'000'000, 64'000'000}) == 25'000'000);
static_assert(adaptive_chunk_bytes(1000.0, 2.5, ChunkBounds{8'000'000, 1'000'000, 64'000'000}) == 64'000'000);
static_assert(adaptive_chunk_bytes(1.0, 2.5, ChunkBounds{8'000'000, 1'000'000, 64'000'000}) == 1'000'000);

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
    CHECK_FALSE(parse_cli(std::vector<std::string_view>{"-4", "-6"}).has_value());
    CHECK_FALSE(
        parse_cli(std::vector<std::string_view>{"--skip-latency", "--skip-download", "--skip-upload"}).has_value());
    CHECK_FALSE(parse_cli(std::vector<std::string_view>{"--header", "missing-colon"}).has_value());
    CHECK_FALSE(parse_cli(std::vector<std::string_view>{"--proxy", "http://bad proxy"}).has_value());
}

TEST_CASE("parse_cli supports IP version, selective phases, and network options", "[parse]") {
    const std::vector<std::string_view> args{
        "-4",       "--latency-only", "--proxy",  "http://127.0.0.1:8080",     "--interface", "en0",
        "--header", "X-Test: 1",      "--header", "Authorization: Bearer abc",
    };
    const auto opts = parse_cli(args);
    REQUIRE(opts.has_value());
    CHECK(opts->m_config.m_ip_version == IpVersion::V4);
    CHECK(opts->m_config.m_run_latency);
    CHECK_FALSE(opts->m_config.m_run_download);
    CHECK_FALSE(opts->m_config.m_run_upload);
    CHECK(opts->m_config.m_proxy == "http://127.0.0.1:8080");
    CHECK(opts->m_config.m_interface == "en0");
    REQUIRE(opts->m_config.m_headers.size() == 2);
    CHECK(opts->m_config.m_headers[0] == "X-Test: 1");

    const auto v6 = parse_cli(std::vector<std::string_view>{"--ipv6", "--skip-upload"});
    REQUIRE(v6.has_value());
    CHECK(v6->m_config.m_ip_version == IpVersion::V6);
    CHECK(v6->m_config.m_run_download);
    CHECK_FALSE(v6->m_config.m_run_upload);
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
    CHECK(json.contains("\"schema_version\": 2"));
    CHECK(json.contains("\"quality\": {\"grade\":\"A+\""));
    CHECK(json.contains("\"mbps\":250.50"));
    CHECK(json.contains("\"mbps\":95.25"));
    CHECK(json.contains("\"colo\": \"BOM\""));

    CHECK(format_speed_with_unit(80.0, SpeedUnit::Mbps) == "80.00 Mbps");
    CHECK(format_speed_with_unit(80.0, SpeedUnit::MBps) == "10.00 MB/s");
    CHECK(csv_escape("a,b\"c") == "\"a,b\"\"c\"");
    const auto csv = format_csv_row(res);
    CHECK(csv.contains(",250.50,280.00,95.25,110.00,A+,"));

    const auto quiet = format_quiet_summary(res, SpeedUnit::MBps);
    CHECK(quiet.contains("down=31.31 MB/s"));

    const auto summary = format_cli_summary(res, false, SpeedUnit::Auto);
    CHECK(summary.contains("250.50 Mbps"));
    CHECK(summary.contains("95.25 Mbps"));
    CHECK_FALSE(summary.contains("\x1b["));

    const auto sla_args = parse_cli(std::vector<std::string_view>{
        "--csv",
        "--units",
        "mbs",
        "--repeat",
        "30",
        "--output",
        "out.csv",
        "--min-download",
        "300",
        "--max-ping",
        "5",
    });
    REQUIRE(sla_args.has_value());
    CHECK(sla_args->m_mode == OutputMode::Csv);
    CHECK(sla_args->m_unit == SpeedUnit::MBps);
    CHECK(sla_args->m_repeat_interval_s == 30);
    CHECK(sla_args->m_output_path == "out.csv");
    CHECK_FALSE(check_thresholds(res, *sla_args).has_value());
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

    CHECK(m.m_graph_mode == GraphMode::Split);
    m = update(std::move(m), ToggleGraphModeMsg{});
    CHECK(m.m_graph_mode == GraphMode::Overlay);
    m = update(std::move(m), RestartRequestedMsg{});
    CHECK(m.m_graph_mode == GraphMode::Overlay);
    m = update(std::move(m), ToggleGraphModeMsg{});
    CHECK(m.m_graph_mode == GraphMode::Split);

    m = update(std::move(m), TestFailedMsg{.m_error = {.m_kind = ErrorKind::Network, .m_message = "offline"}});
    CHECK(m.m_phase == Phase::Failed);
    CHECK(m.m_error.has_value());

    m = update(std::move(m), QuitRequestedMsg{});
    CHECK(m.m_should_quit);

    CHECK_FALSE(m.m_show_history);
    m = update(std::move(m), ToggleHistoryMsg{});
    CHECK(m.m_show_history);
    m = update(std::move(m), HistoryLoadedMsg{
                                 .m_rows = {HistoryRow{
                                     .m_timestamp = "2026-12-29T08:00:00Z",
                                     .m_colo = "BOM",
                                     .m_grade = "A+",
                                     .m_bloat_grade = "A",
                                     .m_ping_avg_ms = 11.0,
                                     .m_download_mbps = 300.0,
                                     .m_upload_mbps = 120.0,
                                 }},
                             });
    auto hist_doc = render_tui(m);
    auto hist_screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(96), ftxui::Dimension::Fixed(24));
    ftxui::Render(hist_screen, hist_doc);
    CHECK(hist_screen.ToString().contains("HISTORY"));
    CHECK(hist_screen.ToString().contains("BOM"));
}

TEST_CASE("chart scale, gauge ratio, histogram, and quality helpers", "[metrics]") {
    CHECK(nice_axis_max(0.0) == Approx(1.0));
    CHECK(nice_axis_max(-5.0) == Approx(1.0));
    CHECK(nice_axis_max(std::nan("")) == Approx(1.0));
    CHECK(nice_axis_max(0.4) == Approx(0.4));
    CHECK(nice_axis_max(0.41) == Approx(0.5));
    CHECK(nice_axis_max(24.75) == Approx(25.0));
    CHECK(nice_axis_max(72.0) == Approx(75.0));
    CHECK(nice_axis_max(180.0) == Approx(200.0));
    CHECK(nice_axis_max(230.0) == Approx(250.0));
    CHECK(nice_axis_max(310.0) == Approx(400.0));

    CHECK(dial_ceiling_mbps(80.0) == Approx(1000.0));
    CHECK(dial_ceiling_mbps(1500.0) == Approx(2500.0));
    CHECK(dial_ceiling_mbps(4200.0) == Approx(5000.0));
    CHECK(dial_ceiling_mbps(8500.0) == Approx(10000.0));
    CHECK(dial_ceiling_mbps(14000.0) == Approx(15000.0));
    CHECK(dial_ceiling_mbps(16000.0) == Approx(20000.0));

    CHECK(speed_gauge_ratio(0.0) == Approx(0.0));
    CHECK(speed_gauge_ratio(-10.0) == Approx(0.0));
    CHECK(speed_gauge_ratio(1000.0, 1000.0) == Approx(1.0));
    CHECK(speed_gauge_ratio(5000.0, 1000.0) == Approx(1.0));
    CHECK(speed_gauge_ratio(10.0) < speed_gauge_ratio(100.0));
    CHECK(speed_gauge_ratio(100.0) < speed_gauge_ratio(500.0));

    CHECK(format_axis_speed(0.0) == "0");
    CHECK(format_axis_speed(0.5) == "500K");
    CHECK(format_axis_speed(2.5) == "2.5");
    CHECK(format_axis_speed(5.0) == "5");
    CHECK(format_axis_speed(100.0) == "100");
    CHECK(format_axis_speed(1000.0) == "1G");
    CHECK(format_axis_speed(2500.0) == "2.5G");
    CHECK(format_axis_ms(0.0) == "0");
    CHECK(format_axis_ms(2.5) == "2.5");
    CHECK(format_axis_ms(5.0) == "5");
    CHECK(format_axis_ms(25.0) == "25");

    CHECK(compute_histogram({}, 5, 0.0, 10.0) == std::vector<std::size_t>{0, 0, 0, 0, 0});
    CHECK(compute_histogram(std::vector<double>{10.0, 12.0, 15.0, 20.0}, 0, 10.0, 20.0).empty());
    const auto flat = compute_histogram(std::vector<double>{15.0, 15.0}, 4, 15.0, 15.0);
    CHECK(flat == std::vector<std::size_t>{0, 0, 2, 0});
    const auto hist = compute_histogram(std::vector<double>{10.0, 11.0, 19.0, 20.0, std::nan("")}, 4, 10.0, 20.0);
    CHECK(hist == std::vector<std::size_t>{2, 0, 0, 2});

    const LatencyStats great_lat{
        .m_min_ms = 8.0,
        .m_avg_ms = 10.0,
        .m_median_ms = 10.0,
        .m_p95_ms = 12.0,
        .m_max_ms = 13.0,
        .m_jitter_ms = 1.0,
        .m_sent = 10,
        .m_received = 10,
        .m_packet_loss_pct = 0.0,
    };
    const TransferStats fast_dl{.m_mbps = 400.0, .m_peak_mbps = 450.0, .m_bytes = 200'000'000, .m_elapsed_s = 4.0};
    const TransferStats fast_ul{.m_mbps = 180.0, .m_peak_mbps = 200.0, .m_bytes = 90'000'000, .m_elapsed_s = 4.0};
    CHECK_FALSE(compute_quality_rating(std::nullopt, fast_dl, fast_ul).has_value());
    CHECK_FALSE(compute_quality_rating(great_lat, std::nullopt, fast_ul).has_value());
    const auto ap = compute_quality_rating(great_lat, fast_dl, fast_ul);
    REQUIRE(ap.has_value());
    CHECK(ap->m_grade == "A+");

    const LatencyStats poor_lat{
        .m_min_ms = 150.0,
        .m_avg_ms = 220.0,
        .m_median_ms = 210.0,
        .m_p95_ms = 320.0,
        .m_max_ms = 350.0,
        .m_jitter_ms = 40.0,
        .m_sent = 10,
        .m_received = 8,
        .m_packet_loss_pct = 20.0,
    };
    const TransferStats slow_dl{.m_mbps = 3.0, .m_peak_mbps = 4.0, .m_bytes = 1'500'000, .m_elapsed_s = 4.0};
    const TransferStats slow_ul{.m_mbps = 1.0, .m_peak_mbps = 1.5, .m_bytes = 500'000, .m_elapsed_s = 4.0};
    const auto grade_d = compute_quality_rating(poor_lat, slow_dl, slow_ul);
    REQUIRE(grade_d.has_value());
    CHECK(grade_d->m_grade == "D");

    CHECK_FALSE(compute_bufferbloat_rating(std::nullopt, great_lat, std::nullopt).has_value());
    CHECK_FALSE(compute_bufferbloat_rating(great_lat, std::nullopt, std::nullopt).has_value());
    const auto bloat_ap = compute_bufferbloat_rating(great_lat, LatencyStats{.m_avg_ms = 12.0}, std::nullopt);
    REQUIRE(bloat_ap.has_value());
    CHECK(bloat_ap->m_grade == "A+");
    const auto bloat_a = compute_bufferbloat_rating(great_lat, LatencyStats{.m_avg_ms = 28.0}, std::nullopt);
    REQUIRE(bloat_a.has_value());
    CHECK(bloat_a->m_grade == "A");
    const auto bloat_f = compute_bufferbloat_rating(great_lat, std::nullopt, LatencyStats{.m_avg_ms = 450.0});
    REQUIRE(bloat_f.has_value());
    CHECK(bloat_f->m_grade == "F");
}

TEST_CASE("FTXUI render_tui outputs expected sections and error banner", "[view]") {
    auto m = initial_model(SpeedTestConfig{}, TerminalSize{.m_cols = 96, .m_rows = 30}, false);
    m = update(std::move(m),
               MetadataReceivedMsg{.m_metadata = make_metadata("203.0.113.9", "FastNet", "Delhi", "", "IN", "DEL")});
    for (int i = 0; i < 6; ++i) {
        m = update(std::move(m), PingSampledMsg{
                                     .m_rtt_ms = 10.0 + static_cast<double>(i) * 2.5,
                                     .m_sequence = static_cast<std::size_t>(i + 1),
                                     .m_total = 6,
                                 });
    }
    m = update(std::move(m), DownloadProgressedMsg{
                                 .m_sample = {.m_elapsed_s = 1.0, .m_bytes = 12'000'000, .m_mbps = 96.0},
                                 .m_progress = 0.25,
                             });
    m = update(std::move(m), DownloadProgressedMsg{
                                 .m_sample = {.m_elapsed_s = 4.0, .m_bytes = 60'000'000, .m_mbps = 140.0},
                                 .m_progress = 0.5,
                             });
    m = update(std::move(m), UploadProgressedMsg{
                                 .m_sample = {.m_elapsed_s = 1.0, .m_bytes = 5'000'000, .m_mbps = 40.0},
                                 .m_progress = 0.25,
                             });
    m = update(std::move(m), UploadProgressedMsg{
                                 .m_sample = {.m_elapsed_s = 4.0, .m_bytes = 28'000'000, .m_mbps = 62.0},
                                 .m_progress = 0.5,
                             });
    m = update(std::move(m), TestFailedMsg{.m_error = {.m_kind = ErrorKind::Network, .m_message = "sample error"}});

    auto doc = render_tui(m);
    auto screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(80), ftxui::Dimension::Fixed(24));
    ftxui::Render(screen, doc);
    const std::string output = screen.ToString();

    const auto has_ansi_color = [](std::string_view s) {
        std::size_t pos = 0;
        while ((pos = s.find("\x1b[", pos)) != std::string_view::npos) {
            const std::size_t code_pos = pos + 2;
            if (code_pos < s.size()) {
                const char ch = s[code_pos];
                if (ch == '3' || ch == '4' || ch == '9') {
                    return true;
                }
            }
            pos = code_pos;
        }
        return false;
    };

    INFO(output);
    CHECK(output.contains("speedtest"));
    CHECK(output.contains("FastNet"));
    CHECK(output.contains("CONNECTION"));
    CHECK(output.contains("LATENCY"));
    CHECK(output.contains("DISTRIBUTION"));
    CHECK(output.contains("DOWNLOAD"));
    CHECK(output.contains("UPLOAD"));
    CHECK(output.contains("Grade"));
    CHECK(output.contains("Split"));
    CHECK(output.contains("sample error"));
    CHECK_FALSE(has_ansi_color(output));

    m = update(std::move(m), ToggleGraphModeMsg{});
    auto overlay_doc = render_tui(m);
    auto overlay_screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(80), ftxui::Dimension::Fixed(24));
    ftxui::Render(overlay_screen, overlay_doc);
    const std::string overlay_output = overlay_screen.ToString();
    INFO(overlay_output);
    CHECK(overlay_output.contains("THROUGHPUT"));
    CHECK(overlay_output.contains("Overlay"));
    CHECK_FALSE(has_ansi_color(overlay_output));

    auto wide_screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(120), ftxui::Dimension::Fixed(34));
    ftxui::Render(wide_screen, overlay_doc);
    const std::string wide_output = wide_screen.ToString();
    CHECK(wide_output.contains("THROUGHPUT"));
    CHECK(wide_output.contains("DISTRIBUTION"));
    CHECK_FALSE(has_ansi_color(wide_output));

    auto idle = initial_model(SpeedTestConfig{}, TerminalSize{.m_cols = 80, .m_rows = 24}, false);
    auto idle_doc = render_tui(idle);
    auto idle_screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(80), ftxui::Dimension::Fixed(24));
    ftxui::Render(idle_screen, idle_doc);
    const std::string idle_output = idle_screen.ToString();
    CHECK(idle_output.contains("awaiting download samples"));
    CHECK(idle_output.contains("awaiting latency probes"));
    CHECK(idle_output.contains("no latency stats yet"));

    m.m_phase = Phase::Download;
    CHECK(render_cli_progress(m).contains("Download"));
}

TEST_CASE("config INI and JSONL history helpers round-trip cleanly", "[storage]") {
    constexpr std::string_view INI = "# comment\n"
                                     "streams = 6\n"
                                     "units = mbs\n"
                                     "no_color = true\n"
                                     "no_history = true\n";
    const auto cfg_args = parse_config_ini(INI);
    REQUIRE(cfg_args.size() == 6);
    CHECK(cfg_args[0] == "--streams");
    CHECK(cfg_args[1] == "6");
    CHECK(cfg_args[4] == "--no-color");
    CHECK(cfg_args[5] == "--no-history");

    const TestResult res{
        .m_metadata = make_metadata("203.0.113.1", "ISP", "Pune", "", "IN", "BOM"),
        .m_latency = LatencyStats{.m_avg_ms = 12.5},
        .m_download_loaded_latency = LatencyStats{.m_avg_ms = 16.0},
        .m_download = TransferStats{.m_mbps = 200.0},
        .m_upload = TransferStats{.m_mbps = 80.0},
        .m_endpoint = "https://speed.cloudflare.com",
        .m_streams = 4,
        .m_timestamp_utc = "2026-12-29T08:00:00Z",
    };
    const auto line = format_history_jsonl(res);
    const auto parsed = parse_history_jsonl(line, 10);
    REQUIRE(parsed.size() == 1);
    CHECK(parsed[0].m_colo == "BOM");
    CHECK(parsed[0].m_download_mbps == Approx(200.0));
    CHECK(parsed[0].m_upload_mbps == Approx(80.0));
    CHECK(parsed[0].m_bloat_grade == "A+");

    const auto table = format_history_table(parsed, SpeedUnit::Mbps);
    CHECK(table.contains("BOM"));
    CHECK(table.contains("200.00 Mbps"));

    const auto delta = format_history_delta(res, parsed[0]);
    CHECK(delta.contains("+0.00 Mbps"));
}

TEST_CASE("backend adapters build protocol-specific endpoint URLs", "[parse]") {
    SpeedTestConfig cf{};
    CHECK(backend_ping_url(cf) == "https://speed.cloudflare.com/__down?bytes=0");
    CHECK(backend_download_url(cf, StreamRequest{.m_stream_index = 2, .m_chunk_bytes = 1024}) ==
          "https://t2.speed.cloudflare.com/__down?bytes=1024");
    CHECK(backend_upload_url(cf, StreamRequest{.m_stream_index = 1, .m_chunk_bytes = 2048}) ==
          "https://t1.speed.cloudflare.com/__up?bytes=2048");

    SpeedTestConfig ls{.m_endpoint = "https://librespeed.example", .m_backend = BackendKind::LibreSpeed};
    CHECK(backend_ping_url(ls) == "https://librespeed.example/backend/empty.php");
    CHECK(backend_download_url(ls, StreamRequest{.m_stream_index = 0, .m_chunk_bytes = 4 * BYTES_PER_MIB}) ==
          "https://librespeed.example/backend/garbage.php?ckSize=4");
    CHECK(backend_upload_url(ls, StreamRequest{.m_stream_index = 0, .m_chunk_bytes = 4 * BYTES_PER_MIB}) ==
          "https://librespeed.example/backend/empty.php");

    SpeedTestConfig gen{.m_endpoint = "http://lan.local:8080", .m_backend = BackendKind::Generic};
    CHECK(backend_ping_url(gen) == "http://lan.local:8080/ping");
    CHECK(backend_download_url(gen, StreamRequest{.m_stream_index = 0, .m_chunk_bytes = 4096}) ==
          "http://lan.local:8080/download?bytes=4096");
    CHECK_FALSE(backend_trace_url(gen).has_value());
    CHECK_FALSE(backend_meta_url(gen).has_value());

    const auto parsed = parse_cli(std::vector<std::string_view>{"--backend", "librespeed"});
    REQUIRE(parsed.has_value());
    CHECK(parsed->m_config.m_backend == BackendKind::LibreSpeed);
    CHECK_FALSE(parse_cli(std::vector<std::string_view>{"--backend", "nope"}).has_value());
}
