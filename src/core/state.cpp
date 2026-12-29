#include "core/state.hpp"

#include "core/domain.hpp"
#include "core/metrics.hpp"

#include <algorithm>
#include <cstddef>
#include <utility>
#include <variant>
#include <vector>

namespace speedtest {

template <class T>
[[nodiscard]] static auto append_bounded(std::vector<T> items, T item, std::size_t max_size) -> std::vector<T> {
    if (items.size() >= max_size) {
        const auto drop_count = items.size() - max_size + 1;
        items.erase(items.begin(), items.begin() + static_cast<std::ptrdiff_t>(drop_count));
    }
    items.push_back(std::move(item));
    return items;
}

[[nodiscard]] static auto reset_for_new_run(const Model& prev) -> Model {
    return Model{
        .m_config = prev.m_config,
        .m_terminal = prev.m_terminal,
        .m_use_color = prev.m_use_color,
        .m_graph_mode = prev.m_graph_mode,
        .m_show_history = prev.m_show_history,
        .m_history_rows = prev.m_history_rows,
        .m_phase = Phase::Metadata,
        .m_run_id = prev.m_run_id + 1,
        .m_frame = prev.m_frame,
        .m_should_quit = false,
        .m_should_restart = true,
        .m_pings_total = prev.m_config.m_ping_count,
    };
}

auto initial_model(SpeedTestConfig config, TerminalSize terminal, bool use_color) -> Model {
    const auto ping_count = config.m_ping_count;
    return Model{
        .m_config = std::move(config),
        .m_terminal = terminal,
        .m_use_color = use_color,
        .m_phase = Phase::Idle,
        .m_pings_total = ping_count,
    };
}

auto update(Model state, const Msg& msg) -> Model {
    state.m_should_restart = false;
    return std::visit(
        Overloaded{
            [&](const PhaseChangedMsg& payload) -> Model {
                state.m_phase = payload.m_phase;
                return std::move(state);
            },
            [&](const MetadataReceivedMsg& payload) -> Model {
                state.m_metadata = payload.m_metadata;
                return std::move(state);
            },
            [&](const PingSampledMsg& payload) -> Model {
                state.m_pings_sent = std::max(state.m_pings_sent, payload.m_sequence);
                state.m_pings_total = std::max(state.m_pings_total, payload.m_total);
                if (payload.m_rtt_ms) {
                    state.m_ping_samples_ms =
                        append_bounded(std::move(state.m_ping_samples_ms), *payload.m_rtt_ms, MAX_HISTORY_SAMPLES);
                }
                state.m_latency = compute_latency_stats(state.m_ping_samples_ms, state.m_pings_sent);
                return std::move(state);
            },
            [&](const LoadedLatencyMsg& payload) -> Model {
                if (payload.m_phase == Phase::Download) {
                    state.m_dl_loaded_rtts_ms =
                        append_bounded(std::move(state.m_dl_loaded_rtts_ms), payload.m_rtt_ms, MAX_HISTORY_SAMPLES);
                    state.m_dl_loaded_latency =
                        compute_latency_stats(state.m_dl_loaded_rtts_ms, state.m_dl_loaded_rtts_ms.size());
                } else if (payload.m_phase == Phase::Upload) {
                    state.m_ul_loaded_rtts_ms =
                        append_bounded(std::move(state.m_ul_loaded_rtts_ms), payload.m_rtt_ms, MAX_HISTORY_SAMPLES);
                    state.m_ul_loaded_latency =
                        compute_latency_stats(state.m_ul_loaded_rtts_ms, state.m_ul_loaded_rtts_ms.size());
                }
                return std::move(state);
            },
            [&](const DownloadProgressedMsg& payload) -> Model {
                state.m_phase = Phase::Download;
                state.m_download_progress = std::clamp(payload.m_progress, 0.0, 1.0);
                state.m_download_current_mbps = std::max(0.0, payload.m_sample.m_mbps);
                state.m_download_bytes = payload.m_sample.m_bytes;
                state.m_download_elapsed_s = std::max(0.0, payload.m_sample.m_elapsed_s);
                state.m_download_samples =
                    append_bounded(std::move(state.m_download_samples), payload.m_sample, MAX_HISTORY_SAMPLES);
                state.m_download = compute_transfer_stats(state.m_download_samples, state.m_download_bytes,
                                                          state.m_download_elapsed_s);
                return std::move(state);
            },
            [&](const UploadProgressedMsg& payload) -> Model {
                state.m_phase = Phase::Upload;
                state.m_upload_progress = std::clamp(payload.m_progress, 0.0, 1.0);
                state.m_upload_current_mbps = std::max(0.0, payload.m_sample.m_mbps);
                state.m_upload_bytes = payload.m_sample.m_bytes;
                state.m_upload_elapsed_s = std::max(0.0, payload.m_sample.m_elapsed_s);
                state.m_upload_samples =
                    append_bounded(std::move(state.m_upload_samples), payload.m_sample, MAX_HISTORY_SAMPLES);
                state.m_upload =
                    compute_transfer_stats(state.m_upload_samples, state.m_upload_bytes, state.m_upload_elapsed_s);
                return std::move(state);
            },
            [&](const TestFinishedMsg& payload) -> Model {
                state.m_phase = Phase::Complete;
                state.m_metadata = payload.m_result.m_metadata;
                if (payload.m_result.m_latency) {
                    state.m_latency = payload.m_result.m_latency;
                }
                if (payload.m_result.m_download_loaded_latency) {
                    state.m_dl_loaded_latency = payload.m_result.m_download_loaded_latency;
                }
                if (payload.m_result.m_upload_loaded_latency) {
                    state.m_ul_loaded_latency = payload.m_result.m_upload_loaded_latency;
                }
                if (payload.m_result.m_download) {
                    state.m_download = payload.m_result.m_download;
                    state.m_download_progress = 1.0;
                    state.m_download_current_mbps = payload.m_result.m_download->m_mbps;
                    state.m_download_bytes = payload.m_result.m_download->m_bytes;
                    state.m_download_elapsed_s = payload.m_result.m_download->m_elapsed_s;
                }
                if (payload.m_result.m_upload) {
                    state.m_upload = payload.m_result.m_upload;
                    state.m_upload_progress = 1.0;
                    state.m_upload_current_mbps = payload.m_result.m_upload->m_mbps;
                    state.m_upload_bytes = payload.m_result.m_upload->m_bytes;
                    state.m_upload_elapsed_s = payload.m_result.m_upload->m_elapsed_s;
                }
                state.m_error.reset();
                return std::move(state);
            },
            [&](const TestFailedMsg& payload) -> Model {
                state.m_phase = Phase::Failed;
                state.m_error = payload.m_error;
                return std::move(state);
            },
            [&](const TestCancelledMsg&) -> Model {
                state.m_phase = Phase::Cancelled;
                return std::move(state);
            },
            [&](const TickMsg& payload) -> Model {
                state.m_frame = payload.m_frame;
                return std::move(state);
            },
            [&](const ResizedMsg& payload) -> Model {
                state.m_terminal = payload.m_size;
                return std::move(state);
            },
            [&](const RestartRequestedMsg&) -> Model { return reset_for_new_run(state); },
            [&](const ToggleGraphModeMsg&) -> Model {
                state.m_graph_mode = state.m_graph_mode == GraphMode::Split ? GraphMode::Overlay : GraphMode::Split;
                return std::move(state);
            },
            [&](const ToggleHistoryMsg&) -> Model {
                state.m_show_history = !state.m_show_history;
                return std::move(state);
            },
            [&](const HistoryLoadedMsg& payload) -> Model {
                state.m_history_rows = payload.m_rows;
                return std::move(state);
            },
            [&](const QuitRequestedMsg&) -> Model {
                state.m_should_quit = true;
                return std::move(state);
            },
        },
        msg);
}

auto to_test_result(const Model& state) -> TestResult {
    return TestResult{
        .m_metadata = state.m_metadata,
        .m_latency = state.m_latency,
        .m_download_loaded_latency = state.m_dl_loaded_latency,
        .m_upload_loaded_latency = state.m_ul_loaded_latency,
        .m_download = state.m_download,
        .m_upload = state.m_upload,
        .m_endpoint = state.m_config.m_endpoint,
        .m_streams = state.m_config.m_stream_count,
    };
}

} // namespace speedtest
