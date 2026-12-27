#include "app.hpp"
#include "parse.hpp"

#include <cstdio>
#include <exception>
#include <print>
#include <ranges>
#include <span>
#include <string_view>
#include <vector>

int main(int argc, char* argv[]) {
    try {
        const std::span<char* const> raw_args{argv, static_cast<std::size_t>(argc)};
        const std::string_view program_name = raw_args.empty() ? "speedtest" : std::string_view{raw_args.front()};
        const auto cli_args = raw_args | std::views::drop(1) |
                              std::views::transform([](const char* s) { return std::string_view{s}; }) |
                              std::ranges::to<std::vector>();

        const auto outcome = speedtest::parse_cli(cli_args).and_then(
            [program_name](const speedtest::CliOptions& opts) { return speedtest::run_app(opts, program_name); });

        if (!outcome) {
            std::println(stderr, "error: {}", outcome.error().m_message);
            return 1;
        }
        return *outcome;
    } catch (const std::exception& ex) {
        std::fputs("fatal error: ", stderr);
        std::fputs(ex.what(), stderr);
        std::fputc('\n', stderr);
        return 1;
    } catch (...) {
        std::fputs("fatal error: unknown exception\n", stderr);
        return 1;
    }
}
