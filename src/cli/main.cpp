#include "cli/app.hpp"
#include "cli/cli.hpp"
#include "cli/storage.hpp"
#include "core/domain.hpp"

#include <cstddef>
#include <cstdio>
#include <exception>
#include <print>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <vector>

auto main(int argc, char* argv[]) -> int {
    try {
        const std::span<char* const> raw_args{argv, static_cast<std::size_t>(argc)};
        const std::string_view program_name = raw_args.empty() ? "sp" : std::string_view{raw_args.front()};
        const auto cfg_path = speedtest::default_config_path();
        const std::vector<std::string> config_args =
            cfg_path ? speedtest::load_config_args(*cfg_path) : std::vector<std::string>{};

        std::vector<std::string_view> combined_args;
        combined_args.reserve(config_args.size() + raw_args.size());
        for (const auto& cfg_arg : config_args) {
            combined_args.emplace_back(cfg_arg);
        }
        for (const char* raw_arg : raw_args | std::views::drop(1)) {
            combined_args.emplace_back(raw_arg);
        }

        const auto outcome = speedtest::parse_cli(combined_args)
                                 .and_then([program_name](const speedtest::CliOptions& opts) -> speedtest::Result<int> {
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
