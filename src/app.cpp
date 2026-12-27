#include "app.hpp"

#include "metrics.hpp"
#include "network.hpp"
#include "parse.hpp"
#include "state.hpp"
#include "view.hpp"

#include <ftxui/component/component.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/screen_interactive.hpp>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <limits>
#include <memory>
#include <mutex>
#include <print>
#include <thread>
#include <utility>

namespace speedtest {
namespace {

[[nodiscard]] bool is_tty_stdin() noexcept {
#ifdef _WIN32
    return ::_isatty(::_fileno(stdin)) == 1;
#else
    return ::isatty(STDIN_FILENO) == 1;
#endif
}

[[nodiscard]] bool is_tty_stdout() noexcept {
#ifdef _WIN32
    return ::_isatty(::_fileno(stdout)) == 1;
#else
    return ::isatty(STDOUT_FILENO) == 1;
#endif
}

[[nodiscard]] bool is_tty_stderr() noexcept {
#ifdef _WIN32
    return ::_isatty(::_fileno(stderr)) == 1;
#else
    return ::isatty(STDERR_FILENO) == 1;
#endif
}

void write_stderr(std::string_view data) noexcept {
#ifdef _WIN32
    const int fd = ::_fileno(stderr);
    const char* ptr = data.data();
    std::size_t remaining = data.size();
    while (remaining > 0) {
        const auto chunk = static_cast<unsigned int>(
            std::min<std::size_t>(remaining, static_cast<std::size_t>(std::numeric_limits<int>::max())));
        const int written = ::_write(fd, ptr, chunk);
        if (written <= 0) {
            return;
        }
        ptr += written;
        remaining -= static_cast<std::size_t>(written);
    }
#else
    const char* ptr = data.data();
    std::size_t remaining = data.size();
    while (remaining > 0) {
        const ssize_t written = ::write(STDERR_FILENO, ptr, remaining);
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            return;
        }
        ptr += written;
        remaining -= static_cast<std::size_t>(written);
    }
#endif
}

[[nodiscard]] bool resolve_color(ColorPolicy policy, bool tty) noexcept {
    switch (policy) {
        case ColorPolicy::Always: return true;
        case ColorPolicy::Never: return false;
        case ColorPolicy::Auto: return tty;
    }
    std::unreachable();
}

[[nodiscard]] constexpr bool is_phase_active(Phase phase) noexcept {
    return phase == Phase::Metadata || phase == Phase::Ping || phase == Phase::Download || phase == Phase::Upload;
}

[[nodiscard]] Result<int> run_cli_or_json(const CliOptions& options) {
    CurlGlobalGuard curl_guard{};
    const bool json_mode = options.m_mode == OutputMode::Json;
    const bool stderr_tty = is_tty_stderr();
    const bool stdout_tty = is_tty_stdout();
    const bool use_color = resolve_color(options.m_color, stdout_tty);
    const bool show_progress = !json_mode && stderr_tty;

    Model model = initial_model(options.m_config, TerminalSize{}, resolve_color(options.m_color, stderr_tty));
    std::size_t frame = 0;
    const auto emit = [&](const Msg& msg) {
        model = update(std::move(model), msg);
        if (show_progress) {
            model = update(std::move(model), TickMsg{.m_frame = ++frame});
            const auto line = "\r\x1b[2K" + render_cli_progress(model);
            write_stderr(line);
        }
    };

    const std::stop_source stop_source{};
    const auto result = run_speedtest(options.m_config, emit, stop_source.get_token());

    if (show_progress) {
        write_stderr("\r\x1b[2K");
    }

    if (!result) {
        return std::unexpected(result.error());
    }
    if (json_mode) {
        std::print("{}", format_json_result(*result));
    } else {
        std::print("{}", format_cli_summary(*result, use_color));
    }
    return 0;
}

void execute_worker(const SpeedTestConfig& cfg, const std::stop_token& st, const EmitFn& post_msg) noexcept {
    try {
        const auto res = run_speedtest(cfg, post_msg, st);
        if (!res) {
            if (res.error().m_kind == ErrorKind::Cancelled || st.stop_requested()) {
                post_msg(TestCancelledMsg{});
            } else {
                post_msg(TestFailedMsg{.m_error = res.error()});
            }
        }
    } catch (const std::exception& ex) {
        try {
            post_msg(TestFailedMsg{.m_error = AppError{.m_kind = ErrorKind::Internal, .m_message = ex.what()}});
        } catch (...) {
            write_stderr("speedtest worker failed to report exception\n");
        }
    } catch (...) {
        write_stderr("speedtest worker terminated by unknown exception\n");
    }
}

[[nodiscard]] bool handle_tui_event(const ftxui::Event& event,
                                    Model& model,
                                    ftxui::ScreenInteractive& screen,
                                    const std::function<void()>& start_worker) {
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
    return false;
}

[[nodiscard]] Result<int> run_tui(const CliOptions& options) {
    if (!is_tty_stdin() || !is_tty_stdout()) {
        return std::unexpected(AppError{
            .m_kind = ErrorKind::Terminal,
            .m_message = "TUI mode requires an interactive terminal (TTY). Use --cli or --json instead.",
        });
    }

    CurlGlobalGuard curl_guard{};
    auto screen = ftxui::ScreenInteractive::Fullscreen();

    // Model is mutated strictly on the FTXUI UI thread via screen.Post / Event handlers.
    Model model = initial_model(options.m_config, TerminalSize{}, resolve_color(options.m_color, true));
    model = update(std::move(model), PhaseChangedMsg{.m_phase = Phase::Metadata});
    std::atomic<std::size_t> active_run_id{model.m_run_id};
    std::atomic<bool> animating{true};

    std::jthread worker{};
    const auto start_worker = [&] {
        if (worker.joinable()) {
            worker.request_stop();
            worker.join();
        }
        const std::size_t this_run_id = model.m_run_id;
        active_run_id.store(this_run_id, std::memory_order_relaxed);
        animating.store(true, std::memory_order_relaxed);

        const auto cfg = std::make_shared<const SpeedTestConfig>(model.m_config);
        worker =
            std::jthread{[cfg, this_run_id, &screen, &model, &active_run_id, &animating](const std::stop_token& st) {
                const auto post_msg = [&](Msg msg) {
                    screen.Post([&model, &active_run_id, &animating, this_run_id, m = std::move(msg)] mutable {
                        if (active_run_id.load(std::memory_order_relaxed) != this_run_id) {
                            return;
                        }
                        model = update(std::move(model), m);
                        animating.store(is_phase_active(model.m_phase), std::memory_order_relaxed);
                    });
                };
                execute_worker(*cfg, st, post_msg);
            }};
    };

    start_worker();

    // Drives smooth spinner animation without busy-waiting when idle.
    std::mutex ticker_mutex{};
    std::condition_variable_any ticker_cv{};
    std::jthread ticker{[&](const std::stop_token& st) {
        std::size_t frame = 0;
        std::unique_lock lock{ticker_mutex};
        while (!st.stop_requested()) {
            ticker_cv.wait_for(lock, st, std::chrono::milliseconds{100}, [&] { return st.stop_requested(); });
            if (st.stop_requested()) {
                break;
            }
            if (animating.load(std::memory_order_relaxed)) {
                const std::size_t next_frame = ++frame;
                screen.Post([&model, next_frame] { model = update(std::move(model), TickMsg{.m_frame = next_frame}); });
            }
        }
    }};

    auto renderer = ftxui::Renderer([&model] { return render_tui(model); });
    auto app_component = ftxui::CatchEvent(
        renderer, [&](const ftxui::Event& event) { return handle_tui_event(event, model, screen, start_worker); });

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

} // namespace

Result<int> run_app(const CliOptions& options, std::string_view program_name) {
    switch (options.m_mode) {
        case OutputMode::Help: std::print("{}", format_help(program_name)); return 0;
        case OutputMode::Version: std::println("speedtest {}", VERSION); return 0;
        case OutputMode::Cli:
        case OutputMode::Json: return run_cli_or_json(options);
        case OutputMode::Tui: return run_tui(options);
    }
    std::unreachable();
}

} // namespace speedtest
