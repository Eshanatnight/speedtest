#ifndef NETWORK_HPP
#define NETWORK_HPP

#include "core/domain.hpp"

#include <functional>
#include <stop_token>

namespace speedtest {

class CurlGlobalGuard {
public:
    CurlGlobalGuard();
    ~CurlGlobalGuard();

    CurlGlobalGuard(const CurlGlobalGuard&) = delete;
    auto operator=(const CurlGlobalGuard&) -> CurlGlobalGuard& = delete;
    CurlGlobalGuard(CurlGlobalGuard&&) = delete;
    auto operator=(CurlGlobalGuard&&) -> CurlGlobalGuard& = delete;
};

using EmitFn = std::function<void(Msg)>;

[[nodiscard]] auto run_speedtest(const SpeedTestConfig& config, const EmitFn& emit, const std::stop_token& stop_token)
    -> Result<TestResult>;

} // namespace speedtest

#endif // NETWORK_HPP
