#pragma once

#include "domain.hpp"

namespace speedtest {

[[nodiscard]] Model initial_model(SpeedTestConfig config, TerminalSize terminal, bool use_color);
[[nodiscard]] Model update(Model state, const Msg& msg);
[[nodiscard]] TestResult to_test_result(const Model& state);

} // namespace speedtest
