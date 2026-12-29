#ifndef STATE_HPP
#define STATE_HPP

#include "core/domain.hpp"

namespace speedtest {

[[nodiscard]] auto initial_model(SpeedTestConfig config, TerminalSize terminal, bool use_color) -> Model;
[[nodiscard]] auto update(Model state, const Msg& msg) -> Model;
[[nodiscard]] auto to_test_result(const Model& state) -> TestResult;

} // namespace speedtest

#endif // STATE_HPP
