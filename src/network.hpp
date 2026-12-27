#pragma once

#include "domain.hpp"

#include <functional>
#include <stop_token>

namespace speedtest {

class CurlGlobalGuard {
public:
    CurlGlobalGuard();
    ~CurlGlobalGuard();

    CurlGlobalGuard(const CurlGlobalGuard&) = delete;
    CurlGlobalGuard& operator=(const CurlGlobalGuard&) = delete;
    CurlGlobalGuard(CurlGlobalGuard&&) = delete;
    CurlGlobalGuard& operator=(CurlGlobalGuard&&) = delete;
};

using EmitFn = std::function<void(Msg)>;

[[nodiscard]] Result<TestResult> run_speedtest(
    const SpeedTestConfig& config,
    const EmitFn& emit,
    const std::stop_token& stop_token);

} // namespace speedtest
