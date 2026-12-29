#include "cli/app.hpp"

#include "cli/cli.hpp"
#include "cli/storage.hpp"
#include "cli/view.hpp"
#include "core/domain.hpp"
#include "core/metrics.hpp"
#include "core/network.hpp"
#include "core/state.hpp"

#include <ftxui/component/component.hpp>
#include <ftxui/component/component_base.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/node.hpp>
#ifdef _WIN32
#include <io.h>

#include <algorithm>
#include <limits>
#else
#include <unistd.h>
#endif

#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <expected>
#include <fstream>
#include <functional>
#include <ios>
#include <memory>
#include <mutex>
#include <print>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace speedtest {

static constexpr auto TICK_INTERVAL = std::chrono::milliseconds{100};
static constexpr auto SIGNAL_POLL_INTERVAL = std::chrono::milliseconds{50};
static constexpr int EXIT_CANCELLED = 130;
static constexpr int EXIT_THRESHOLD_FAILED = 2;

static_assert(std::atomic<std::sig_atomic_t>::is_always_lock_free);
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
static constinit std::atomic<std::sig_atomic_t> s_cancel_signal{0};

extern "C" {
static void handle_cancel_signal(int signal_num) noexcept {
    s_cancel_signal.store(static_cast<std::sig_atomic_t>(signal_num), std::memory_order_relaxed);
}
}

namespace {

class SignalCancellationGuard {
public:
    explicit SignalCancellationGuard(std::stop_source stop_source) : m_stop_source(std::move(stop_source)) {
        s_cancel_signal.store(0, std::memory_order_relaxed);
#ifdef _WIN32
        m_prev_sigint = std::signal(SIGINT, handle_cancel_signal);
        m_prev_sigterm = std::signal(SIGTERM, handle_cancel_signal);
#else
        struct sigaction action{};                  // NOLINT(misc-include-cleaner)
        action.sa_handler = handle_cancel_signal;   // NOLINT(misc-include-cleaner)
        sigemptyset(&action.sa_mask);               // NOLINT(misc-include-cleaner)
        sigaction(SIGINT, &action, &m_prev_sigint); // NOLINT(misc-include-cleaner)
        sigaction(SIGTERM, &action, &m_prev_sigterm);
#endif
        m_watcher = std::jthread{[this](const std::stop_token& watch_stop) -> void {
            std::unique_lock lock{m_mutex};
            while (!watch_stop.stop_requested()) {
                if (s_cancel_signal.load(std::memory_order_relaxed) != 0) {
                    m_stop_source.request_stop();
                    return;
                }
                m_cv.wait_for(lock, watch_stop, SIGNAL_POLL_INTERVAL,
                              [&] -> bool { return watch_stop.stop_requested(); });
            }
        }};
    }

    ~SignalCancellationGuard() {
        m_watcher.request_stop();
        m_cv.notify_all();
        if (m_watcher.joinable()) {
            m_watcher.join();
        }
#ifdef _WIN32
        std::signal(SIGINT, m_prev_sigint);
        std::signal(SIGTERM, m_prev_sigterm);
#else
        sigaction(SIGINT, &m_prev_sigint, nullptr);
        sigaction(SIGTERM, &m_prev_sigterm, nullptr);
#endif
    }

    SignalCancellationGuard(const SignalCancellationGuard&) = delete;
    auto operator=(const SignalCancellationGuard&) -> SignalCancellationGuard& = delete;
    SignalCancellationGuard(SignalCancellationGuard&&) = delete;
    auto operator=(SignalCancellationGuard&&) -> SignalCancellationGuard& = delete;

private:
    std::stop_source m_stop_source;
    std::mutex m_mutex{};
    std::condition_variable_any m_cv{};
    std::jthread m_watcher{};
#ifdef _WIN32
    using SignalHandler = void (*)(int);
    SignalHandler m_prev_sigint = SIG_DFL;
    SignalHandler m_prev_sigterm = SIG_DFL;
#else
    struct sigaction m_prev_sigint{};
    struct sigaction m_prev_sigterm{};
#endif
};

} // namespace

[[nodiscard]] static auto is_tty_stdin() noexcept -> bool {
#ifdef _WIN32
    return ::_isatty(::_fileno(stdin)) == 1;
#else
    return ::isatty(STDIN_FILENO) == 1;
#endif
}

[[nodiscard]] static auto is_tty_stdout() noexcept -> bool {
#ifdef _WIN32
    return ::_isatty(::_fileno(stdout)) == 1;
#else
    return ::isatty(STDOUT_FILENO) == 1;
#endif
}

[[nodiscard]] static auto is_tty_stderr() noexcept -> bool {
#ifdef _WIN32
    return ::_isatty(::_fileno(stderr)) == 1;
#else
    return ::isatty(STDERR_FILENO) == 1;
#endif
}

static auto write_stderr(std::string_view data) noexcept -> void {
#ifdef _WIN32
    const int desc = ::_fileno(stderr);
    std::string_view remaining = data;
    while (!remaining.empty()) {
        const auto chunk = static_cast<unsigned int>(
            std::min<std::size_t>(remaining.size(), static_cast<std::size_t>(std::numeric_limits<int>::max())));
        const int written = ::_write(desc, remaining.data(), chunk);
        if (written <= 0) {
            return;
        }
        remaining.remove_prefix(static_cast<std::size_t>(written));
    }
#else
    std::string_view remaining = data;
    while (!remaining.empty()) {
        const auto written = ::write(STDERR_FILENO, remaining.data(), remaining.size());
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            return;
        }
        remaining.remove_prefix(static_cast<std::size_t>(written));
    }
#endif
}

[[nodiscard]] static auto resolve_color(ColorPolicy policy, bool tty) noexcept -> bool {
    switch (policy) {
        case ColorPolicy::Always: return true;
        case ColorPolicy::Never: return false;
        case ColorPolicy::Auto: return tty;
    }
    std::unreachable();
}

[[nodiscard]] static constexpr auto is_phase_active(Phase phase) noexcept -> bool {
    return phase == Phase::Metadata || phase == Phase::Ping || phase == Phase::Download || phase == Phase::Upload;
}

[[nodiscard]] static auto
format_non_tui_output(const TestResult& result, const CliOptions& options, bool use_color, bool include_csv_header)
    -> std::string {
    switch (options.m_mode) {
        case OutputMode::Json: return format_json_result(result);
        case OutputMode::Csv:
            return include_csv_header ? std::string{format_csv_header()} + format_csv_row(result)
                                      : format_csv_row(result);
        case OutputMode::Quiet: return format_quiet_summary(result, options.m_unit);
        case OutputMode::Cli:
        case OutputMode::Tui:
        case OutputMode::History:
        case OutputMode::Help:
        case OutputMode::Version: return format_cli_summary(result, use_color, options.m_unit);
    }
    std::unreachable();
}

[[nodiscard]] static auto emit_output(std::string_view payload, const CliOptions& options, bool append_file)
    -> Result<void> {
    if (options.m_output_path.empty()) {
        std::print("{}", payload);
        if (std::fflush(stdout) != 0) {
            return std::unexpected(AppError{
                .m_kind = ErrorKind::Internal,
                .m_message = "Failed to flush stdout",
            });
        }
        return {};
    }
    const auto mode = append_file ? (std::ios::out | std::ios::app) : (std::ios::out | std::ios::trunc);
    std::ofstream file{options.m_output_path, mode};
    if (!file) {
        return std::unexpected(AppError{
            .m_kind = ErrorKind::Internal,
            .m_message = "Failed to open output file for writing",
        });
    }
    file.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    if (!file) {
        return std::unexpected(AppError{
            .m_kind = ErrorKind::Internal,
            .m_message = "Failed to write output file",
        });
    }
    return {};
}

[[nodiscard]] static auto wait_for_repeat(std::size_t interval_s, const std::stop_token& stop_token) -> bool {
    std::mutex mutex{};
    std::condition_variable_any cond{};
    std::unique_lock lock{mutex};
    cond.wait_for(lock, stop_token, std::chrono::seconds{static_cast<std::int64_t>(interval_s)},
                  [&] -> bool { return stop_token.stop_requested(); });
    return !stop_token.stop_requested();
}

[[nodiscard]] static auto
persist_and_format_result(const TestResult& result, const CliOptions& options, bool use_color, bool first_iteration)
    -> Result<void> {
    const bool machine_mode =
        options.m_mode == OutputMode::Json || options.m_mode == OutputMode::Csv || options.m_mode == OutputMode::Quiet;
    const auto history_path = default_history_path();
    const auto prev_entries =
        (history_path && !machine_mode) ? load_history(*history_path, 1) : std::vector<HistoryEntry>{};

    auto payload = format_non_tui_output(result, options, use_color, first_iteration);
    if (!machine_mode && !prev_entries.empty()) {
        payload += format_history_delta(result, prev_entries.back());
    }
    if (const auto written = emit_output(payload, options, !first_iteration); !written) {
        return std::unexpected(written.error());
    }
    if (!options.m_no_history && history_path) {
        [[maybe_unused]] const auto saved = append_history(*history_path, result);
    }
    return {};
}

[[nodiscard]] static auto run_cli_or_json(const CliOptions& options) -> Result<int> {
    const CurlGlobalGuard curl_guard{};
    const bool machine_mode =
        options.m_mode == OutputMode::Json || options.m_mode == OutputMode::Csv || options.m_mode == OutputMode::Quiet;
    const bool stderr_tty = is_tty_stderr();
    const bool use_color = resolve_color(options.m_color, is_tty_stdout());
    const bool show_progress = !machine_mode && stderr_tty;

    const std::stop_source stop_source{};
    const SignalCancellationGuard signal_guard{stop_source};
    const auto stop_token = stop_source.get_token();

    bool first_iteration = true;
    int exit_code = 0;

    while (true) {
        Model model = initial_model(options.m_config, TerminalSize{}, resolve_color(options.m_color, stderr_tty));
        std::size_t frame = 0;
        const auto emit = [&](const Msg& msg) -> void {
            model = update(std::move(model), msg);
            if (show_progress) {
                model = update(std::move(model), TickMsg{.m_frame = ++frame});
                write_stderr("\r\x1b[2K" + render_cli_progress(model));
            }
        };

        const auto result = run_speedtest(options.m_config, emit, stop_token);
        if (show_progress) {
            write_stderr("\r\x1b[2K");
        }
        if (!result) {
            if (result.error().m_kind == ErrorKind::Cancelled) {
                if (!machine_mode) {
                    write_stderr("Cancelled.\n");
                }
                return EXIT_CANCELLED;
            }
            return std::unexpected(result.error());
        }
        if (const auto emitted = persist_and_format_result(*result, options, use_color, first_iteration); !emitted) {
            return std::unexpected(emitted.error());
        }
        first_iteration = false;

        if (const auto sla = check_thresholds(*result, options); !sla) {
            write_stderr(sla.error().m_message + "\n");
            exit_code = EXIT_THRESHOLD_FAILED;
        }
        if (options.m_repeat_interval_s == 0 || !wait_for_repeat(options.m_repeat_interval_s, stop_token)) {
            break;
        }
    }
    return exit_code;
}

static auto execute_worker(const SpeedTestConfig& cfg, const std::stop_token& stop_tok, const EmitFn& post_msg) noexcept
    -> void {
    try {
        const auto res = run_speedtest(cfg, post_msg, stop_tok);
        if (!res) {
            if (res.error().m_kind == ErrorKind::Cancelled || stop_tok.stop_requested()) {
                post_msg(TestCancelledMsg{});
            } else {
                post_msg(TestFailedMsg{.m_error = res.error()});
            }
        }
    } catch (const std::exception& exc) {
        try {
            post_msg(TestFailedMsg{.m_error = AppError{.m_kind = ErrorKind::Internal, .m_message = exc.what()}});
        } catch (...) {
            write_stderr("speedtest worker failed to report exception\n");
        }
    } catch (...) {
        write_stderr("speedtest worker terminated by unknown exception\n");
    }
}

[[nodiscard]] static auto handle_tui_event(const ftxui::Event& event,
                                           Model& model,
                                           ftxui::ScreenInteractive& screen,
                                           const std::function<void()>& start_worker) -> bool {
    if (event == ftxui::Event::Character('q') || event == ftxui::Event::Character('Q') ||
        event == ftxui::Event::Escape) {
        model = update(std::move(model), QuitRequestedMsg{});
        screen.Exit();
        return true;
    }
    if (event == ftxui::Event::Character('r') || event == ftxui::Event::Character('R') ||
        event == ftxui::Event::Return) {
        model = update(std::move(model), RestartRequestedMsg{});
        if (model.m_should_restart) {
            model.m_should_restart = false;
            start_worker();
        }
        return true;
    }
    if (event == ftxui::Event::Character('g') || event == ftxui::Event::Character('G') || event == ftxui::Event::Tab) {
        model = update(std::move(model), ToggleGraphModeMsg{});
        return true;
    }
    if (event == ftxui::Event::Character('h') || event == ftxui::Event::Character('H')) {
        model = update(std::move(model), ToggleHistoryMsg{});
        return true;
    }
    return false;
}

[[nodiscard]] static auto load_tui_history_rows(std::size_t limit) -> std::vector<HistoryRow> {
    const auto path = default_history_path();
    if (!path) {
        return {};
    }
    const auto loaded = load_history(*path, limit);
    std::vector<HistoryRow> rows;
    rows.reserve(loaded.size());
    for (const auto& entry : loaded) {
        rows.push_back(HistoryRow{
            .m_timestamp = entry.m_timestamp,
            .m_colo = entry.m_colo,
            .m_grade = entry.m_grade,
            .m_bloat_grade = entry.m_bloat_grade,
            .m_ping_avg_ms = entry.m_ping_avg_ms,
            .m_download_mbps = entry.m_download_mbps,
            .m_upload_mbps = entry.m_upload_mbps,
        });
    }
    return rows;
}

[[nodiscard]] static auto run_tui(const CliOptions& options) -> Result<int> {
    if (!is_tty_stdin() || !is_tty_stdout()) {
        return std::unexpected(AppError{
            .m_kind = ErrorKind::Terminal,
            .m_message = "TUI mode requires an interactive terminal (TTY). Use --cli or --json instead.",
        });
    }

    const CurlGlobalGuard curl_guard{};
    auto screen = ftxui::ScreenInteractive::Fullscreen();

    // Model is mutated strictly on the FTXUI UI thread via screen.Post / Event handlers.
    Model model = initial_model(options.m_config, TerminalSize{}, resolve_color(options.m_color, true));
    model = update(std::move(model), HistoryLoadedMsg{.m_rows = load_tui_history_rows(DEFAULT_HISTORY_LIMIT)});
    model = update(std::move(model), PhaseChangedMsg{.m_phase = Phase::Metadata});
    std::atomic<std::size_t> active_run_id{model.m_run_id};
    std::atomic<bool> animating{true};

    std::jthread worker{};
    const auto start_worker = [&] -> void {
        if (worker.joinable()) {
            worker.request_stop();
            worker.join();
        }
        const std::size_t this_run_id = model.m_run_id;
        active_run_id.store(this_run_id, std::memory_order_relaxed);
        animating.store(true, std::memory_order_relaxed);

        const auto cfg = std::make_shared<const SpeedTestConfig>(model.m_config);
        worker = std::jthread{
            [cfg, this_run_id, &screen, &model, &active_run_id, &animating](const std::stop_token& stop_tok) -> void {
                const auto post_msg = [&](Msg msg) -> void {
                    screen.Post([&screen, &model, &active_run_id, &animating, this_run_id,
                                 queued = std::move(msg)] mutable -> void {
                        if (active_run_id.load(std::memory_order_relaxed) != this_run_id) {
                            return;
                        }
                        model = update(std::move(model), queued);
                        animating.store(is_phase_active(model.m_phase), std::memory_order_relaxed);
                        // FTXUI v7 Post(Closure) does not invalidate frame_valid_; Event::Custom forces a redraw.
                        screen.PostEvent(ftxui::Event::Custom);
                    });
                };
                execute_worker(*cfg, stop_tok, post_msg);
            }};
    };

    start_worker();

    // Drives smooth spinner animation without busy-waiting when idle.
    std::mutex ticker_mutex{};
    std::condition_variable_any ticker_cv{};
    std::jthread ticker{[&](const std::stop_token& stop_tok) -> void {
        std::size_t frame = 0;
        std::unique_lock lock{ticker_mutex};
        while (!stop_tok.stop_requested()) {
            ticker_cv.wait_for(lock, stop_tok, TICK_INTERVAL, [&] -> bool { return stop_tok.stop_requested(); });
            if (stop_tok.stop_requested()) {
                break;
            }
            if (animating.load(std::memory_order_relaxed)) {
                const std::size_t next_frame = ++frame;
                screen.Post([&screen, &model, next_frame] -> void {
                    model = update(std::move(model), TickMsg{.m_frame = next_frame});
                    screen.PostEvent(ftxui::Event::Custom);
                });
            }
        }
    }};

    const ftxui::Component renderer = ftxui::Renderer([&model] -> ftxui::Element { return render_tui(model); });
    const ftxui::Component app_component = ftxui::CatchEvent(renderer, [&](const ftxui::Event& event) -> bool {
        return handle_tui_event(event, model, screen, start_worker);
    });

    screen.Loop(app_component);

    // Stop and join background threads before model/screen leave scope.
    ticker.request_stop();
    ticker_cv.notify_all();
    if (ticker.joinable()) {
        ticker.join();
    }
    if (worker.joinable()) {
        worker.request_stop();
        worker.join();
    }

    return 0;
}

auto run_app(const CliOptions& options, std::string_view program_name) -> Result<int> {
    switch (options.m_mode) {
        case OutputMode::Help: std::print("{}", format_help(program_name)); return 0;
        case OutputMode::Version: std::println("speedtest {}", VERSION); return 0;
        case OutputMode::History: {
            const auto path = default_history_path();
            const auto entries = path ? load_history(*path, options.m_history_limit) : std::vector<HistoryEntry>{};
            std::print("{}", format_history_table(entries, options.m_unit));
            return 0;
        }
        case OutputMode::Cli:
        case OutputMode::Json:
        case OutputMode::Csv:
        case OutputMode::Quiet: return run_cli_or_json(options);
        case OutputMode::Tui: return run_tui(options);
    }
    std::unreachable();
}

} // namespace speedtest
