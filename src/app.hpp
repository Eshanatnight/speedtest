#ifndef APP_HPP
#define APP_HPP

#include "domain.hpp"

#include <string_view>

namespace speedtest {

[[nodiscard]] auto run_app(const CliOptions& options, std::string_view program_name) -> Result<int>;

} // namespace speedtest

#endif // APP_HPP
