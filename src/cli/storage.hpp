#ifndef STORAGE_HPP
#define STORAGE_HPP

#include "core/domain.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace speedtest {

inline constexpr std::size_t DEFAULT_HISTORY_LIMIT = 20;

struct HistoryEntry {
    std::string m_timestamp;
    std::string m_endpoint;
    std::string m_colo;
    std::string m_grade;
    std::string m_bloat_grade;
    double m_ping_avg_ms = 0.0;
    double m_download_mbps = 0.0;
    double m_upload_mbps = 0.0;
};

[[nodiscard]] auto default_config_path() -> std::optional<std::filesystem::path>;
[[nodiscard]] auto default_history_path() -> std::optional<std::filesystem::path>;

[[nodiscard]] auto parse_config_ini(std::string_view content) -> std::vector<std::string>;
[[nodiscard]] auto load_config_args(const std::filesystem::path& path) -> std::vector<std::string>;

[[nodiscard]] auto format_history_jsonl(const TestResult& result) -> std::string;
[[nodiscard]] auto parse_history_jsonl(std::string_view content, std::size_t max_entries) -> std::vector<HistoryEntry>;
[[nodiscard]] auto append_history(const std::filesystem::path& path, const TestResult& result) -> Result<void>;
[[nodiscard]] auto load_history(const std::filesystem::path& path, std::size_t max_entries)
    -> std::vector<HistoryEntry>;
[[nodiscard]] auto format_history_table(std::span<const HistoryEntry> entries, SpeedUnit unit) -> std::string;
[[nodiscard]] auto format_history_delta(const TestResult& current, const HistoryEntry& previous) -> std::string;

} // namespace speedtest

#endif // STORAGE_HPP
