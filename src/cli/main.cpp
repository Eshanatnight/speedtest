#include "cli/app.hpp"
#include "cli/cli.hpp"
#include "core/domain.hpp"

#include <cstddef>
#include <cstdio>
#include <exception>
#include <print>
#include <ranges>
#include <span>
#include <string_view>
#include <vector>

auto main(int argc, char* argv[]) -> int {
    try {
        const std::span<char* const> raw_args{argv, static_cast<std::size_t>(argc)};
        const std::string_view program_name = raw_args.empty() ? "sp" : std::string_view{raw_args.front()};
        const auto cli_args = raw_args | std::views::drop(1) |
                              std::views::transform([](const char* arg) -> std::string_view { return arg; }) |
                              std::ranges::to<std::vector>();

        const auto outcome = speedtest::parse_cli(cli_args).and_then(
            [program_name](const speedtest::CliOptions& opts) -> speedtest::Result<int> {
                return speedtest::run_app(opts, program_name);
            });

        if (!outcome) {
            std::println(stderr, "error: {}", outcome.error().m_message);
            return 1;
        }
        return *outcome;
    } catch (const std::exception& exc) {
        static_cast<void>(std::fputs("fatal error: ", stderr));
        static_cast<void>(std::fputs(exc.what(), stderr));
        static_cast<void>(std::fputc('\n', stderr));
        return 1;
    } catch (...) {
        static_cast<void>(std::fputs("fatal error: unknown exception\n", stderr));
        return 1;
    }
}
