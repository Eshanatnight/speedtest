#pragma once

#include "domain.hpp"

namespace speedtest {

[[nodiscard]] Result<int> run_app(const CliOptions& options, std::string_view program_name);

} // namespace speedtest
