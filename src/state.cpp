#include "state.hpp"

#include "metrics.hpp"

#include <algorithm>

namespace speedtest {
namespace {

template <class T> [[nodiscard]] std::vector<T> append_bounded(std::vector<T> items, T item, std::size_t max_size) {
    if (items.size() >= max_size) {
        const auto drop_count = items.size() - max_size + 1;
        items.erase(items.begin(), items.begin() + static_cast<std::ptrdiff_t>(drop_count));
    }
    items.push_back(std::move(item));
    return items;
}

[[nodiscard]] Model reset_for_new_run(const Model& prev) {
    return Model{
        .m_config = prev.m_config,
        .m_terminal = prev.m_terminal,
        .m_use_color = prev.m_use_color,
        .m_phase = Phase::Metadata,
        .m_run_id = prev.m_run_id + 1,
        .m_frame = prev.m_frame,
        .m_should_quit = false,
        .m_should_restart = true,
        .m_pings_total = prev.m_config.m_ping_count,
    };
}

} // namespace

Model initial_model(SpeedTestConfig config, TerminalSize terminal, bool use_color) {
    const auto ping_count = config.m_ping_count;
    return Model{
        .m_config = std::move(config),
        .m_terminal = terminal,
        .m_use_color = use_color,
        .m_phase = Phase::Idle,
        .m_pings_total = ping_count,
    };
}

Model update(Model state, const Msg& msg) {
    state.m_should_restart = false;
    return std::visit(Overloaded{
                          [&](const PhaseChangedMsg& m) -> Model {
                              state.m_phase = m.m_phase;
                              return std::move(state);
                          },
                          [&](const MetadataReceivedMsg& m) -> Model {
                              state.m_metadata = m.m_metadata;
                              return std::move(state);
                          },
                          [&](const PingSampledMsg& m) -> Model {
                              state.m_pings_sent = std::max(state.m_pings_sent, m.m_sequence);
                              state.m_pings_total = std::max(state.m_pings_total, m.m_total);
                              if (m.m_rtt_ms) {
                                  state.m_ping_samples_ms = append_bounded(std::move(state.m_ping_samples_ms),
                                                                           *m.m_rtt_ms, MAX_HISTORY_SAMPLES);
                              }
                              state.m_latency = compute_latency_stats(state.m_ping_samples_ms, state.m_pings_sent);
                              return std::move(state);
                          },
                          [&](const DownloadProgressedMsg& m) -> Model {
                              state.m_phase = Phase::Download;
                              state.m_download_progress = std::clamp(m.m_progress, 0.0, 1.0);
                              state.m_download_current_mbps = std::max(0.0, m.m_sample.m_mbps);
                              state.m_download_bytes = m.m_sample.m_bytes;
                              state.m_download_elapsed_s = std::max(0.0, m.m_sample.m_elapsed_s);
                              state.m_download_samples =
                                  append_bounded(std::move(state.m_download_samples), m.m_sample, MAX_HISTORY_SAMPLES);
                              state.m_download = compute_transfer_stats(
                                  state.m_download_samples, state.m_download_bytes, state.m_download_elapsed_s);
                              return std::move(state);
                          },
                          [&](const UploadProgressedMsg& m) -> Model {
                              state.m_phase = Phase::Upload;
                              state.m_upload_progress = std::clamp(m.m_progress, 0.0, 1.0);
                              state.m_upload_current_mbps = std::max(0.0, m.m_sample.m_mbps);
                              state.m_upload_bytes = m.m_sample.m_bytes;
                              state.m_upload_elapsed_s = std::max(0.0, m.m_sample.m_elapsed_s);
                              state.m_upload_samples =
                                  append_bounded(std::move(state.m_upload_samples), m.m_sample, MAX_HISTORY_SAMPLES);
                              state.m_upload = compute_transfer_stats(state.m_upload_samples, state.m_upload_bytes,
                                                                      state.m_upload_elapsed_s);
                              return std::move(state);
                          },
                          [&](const TestFinishedMsg& m) -> Model {
                              state.m_phase = Phase::Complete;
                              state.m_metadata = m.m_result.m_metadata;
                              if (m.m_result.m_latency) {
                                  state.m_latency = m.m_result.m_latency;
                              }
                              if (m.m_result.m_download) {
                                  state.m_download = m.m_result.m_download;
                                  state.m_download_progress = 1.0;
                                  state.m_download_current_mbps = m.m_result.m_download->m_mbps;
                                  state.m_download_bytes = m.m_result.m_download->m_bytes;
                                  state.m_download_elapsed_s = m.m_result.m_download->m_elapsed_s;
                              }
                              if (m.m_result.m_upload) {
                                  state.m_upload = m.m_result.m_upload;
                                  state.m_upload_progress = 1.0;
                                  state.m_upload_current_mbps = m.m_result.m_upload->m_mbps;
                                  state.m_upload_bytes = m.m_result.m_upload->m_bytes;
                                  state.m_upload_elapsed_s = m.m_result.m_upload->m_elapsed_s;
                              }
                              state.m_error.reset();
                              return std::move(state);
                          },
                          [&](const TestFailedMsg& m) -> Model {
                              state.m_phase = Phase::Failed;
                              state.m_error = m.m_error;
                              return std::move(state);
                          },
                          [&](const TestCancelledMsg&) -> Model {
                              state.m_phase = Phase::Cancelled;
                              return std::move(state);
                          },
                          [&](const TickMsg& m) -> Model {
                              state.m_frame = m.m_frame;
                              return std::move(state);
                          },
                          [&](const ResizedMsg& m) -> Model {
                              state.m_terminal = m.m_size;
                              return std::move(state);
                          },
                          [&](const RestartRequestedMsg&) -> Model { return reset_for_new_run(state); },
                          [&](const QuitRequestedMsg&) -> Model {
                              state.m_should_quit = true;
                              return std::move(state);
                          },
                      },
                      msg);
}

TestResult to_test_result(const Model& state) {
    return TestResult{
        .m_metadata = state.m_metadata,
        .m_latency = state.m_latency,
        .m_download = state.m_download,
        .m_upload = state.m_upload,
        .m_endpoint = state.m_config.m_endpoint,
        .m_streams = state.m_config.m_stream_count,
    };
}

} // namespace speedtest
