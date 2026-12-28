# speedtest

An internet speed test CLI and interactive TUI written in **C++23** using a **functional core / imperative shell** design and the **Elm Architecture (TEA)**.

All C++ library dependencies are fetched automatically via CMake `FetchContent`.

## Features

- **Three output modes**:
  - **CLI** (default) — live progress spinner/bar on `stderr` and a formatted summary on `stdout`
  - **TUI** (`--tui` / `-t`) — live **FTXUI** fullscreen dashboard (fits cleanly in `80×24` terminals and scales upward) with gradient phase stepper/progress bar, semicircular Braille speedometer dials, live Braille area/overlay throughput charts, latency probe graph, RTT box-whisker & histogram distribution card, and connection quality grade
  - **JSON** (`--json`) — machine-readable results on `stdout`
- **Multi-stream HTTPS transfers** using `libcurl` (`curl_multi`) with configurable stream count and phase duration
- **Latency analytics** — min, avg, median, p95, max, jitter (mean absolute consecutive delta), and packet loss using persistent keep-alive probes with `Server-Timing` (`cfRequestDuration`) subtraction
- **Warmup-aware throughput** — excludes initial TCP slow-start warmup when computing steady-state download/upload speeds, alongside peak Mbps
- **Functional C++23 core** — immutable value types, `std::expected`, `std::variant` message passing, monadic `std::optional` chains, C++23 ranges (`views`, `ranges::fold_left`, `ranges::to`), `uz` size literals, and zero I/O in the core library
- **Clean cancellation & rerun** — `std::stop_token` cancels active transfers immediately when quitting or rerunning in TUI mode

## Dependencies

### Fetched Automatically via CMake `FetchContent`

| Library | Version | Purpose |
|---|---|---|
| [FTXUI](https://github.com/ArthurSonzogni/FTXUI) | `v7.0.3` | Declarative TUI DOM, graphs, gauges, and event loop |
| [libcurl](https://github.com/curl/curl) | `8.24.0` | Static HTTP/HTTPS-only multi-stream network transfers |
| [Catch2](https://github.com/catchorg/Catch2) | `v3.16.1` | Unit tests (fetched when `BUILD_TESTING=ON`) |

### System Prerequisites

- C++23 compiler (tested with Homebrew **Clang 23.1.8**)
- **CMake 3.25+** and **Ninja**
- **OpenSSL** development headers/libraries (used by `libcurl` for TLS)
- Optional: **clang-tidy** for static analysis

> **Note:** First-time configuration for each preset downloads the `FetchContent` release tarballs into `build/<preset>/_deps`.

## Build & Test

Presets are defined in `CMakePresets.json` (`debug` enables ASan + UBSan; both enable `-Werror` on project targets and export `compile_commands.json`).

```bash
# Configure, build, and run Catch2 unit tests (Debug + ASan/UBSan)
cmake --preset debug
cmake --build --preset debug
ctest --preset debug --output-on-failure

# Release build
cmake --preset release
cmake --build --preset release
ctest --preset release --output-on-failure
```

### Linting

```bash
clang-tidy -p build/debug \
  --checks='-*,bugprone-use-after-move,clang-diagnostic-*,cppcoreguidelines-narrowing-conversions' \
  --extra-arg=-Wall \
  src/core/*.cpp src/cli/*.cpp
```

## Usage

```bash
# Default CLI mode
./build/debug/sp

# Interactive FTXUI TUI mode
./build/debug/sp --tui

# Quick test (5 pings, 2 streams, 4s per phase)
./build/debug/sp --quick

# Machine-readable JSON output
./build/debug/sp --json

# Custom parameters and endpoint
./build/debug/sp --pings 15 --streams 4 --duration 10 --endpoint https://speed.cloudflare.com

# Disable ANSI colors
./build/debug/sp --no-color
```

### CLI Options

| Option | Values / Default | Description |
|---|---|---|
| `--cli` | default | Run non-interactive CLI mode |
| `-t`, `--tui` | — | Launch interactive fullscreen FTXUI mode (requires a TTY) |
| `--json` | — | Emit final result as JSON to `stdout` |
| `--quick` | preset | Use `5` pings, `2` streams, `4s` per phase (explicit flags override individual values) |
| `--pings <n>` | `1..50` (default `10`) | Number of latency probes |
| `--streams <n>` | `1..8` (default `4`) | Parallel download/upload streams |
| `--duration <s>` | `1..60` (default `8`) | Duration in seconds per transfer phase |
| `--endpoint <url>` | `https://speed.cloudflare.com` | Base `https://` or `http://` server URL |
| `--color` | — | Force ANSI colors |
| `--no-color` | — | Disable ANSI colors |
| `-v`, `--version` | — | Show version |
| `-h`, `--help` | — | Show help text |

### TUI Controls

| Key | Action |
|---|---|
| `r` / `R` / `Enter` | Cancel current run (if active) and rerun |
| `g` / `G` / `Tab` | Toggle throughput chart between Split and Overlay views |
| `q` / `Q` / `Esc` | Quit cleanly |

### Example JSON Output

```json
{
  "version": "0.1.0",
  "endpoint": "https://speed.cloudflare.com",
  "streams": 1,
  "metadata": {
    "ip": "2405:201:800c:c943:bcfe:9563:1be7:dc50",
    "isp": "",
    "city": "",
    "region": "",
    "country": "IN",
    "colo": "NAG"
  },
  "latency": {"min_ms":79.42,"avg_ms":79.61,"median_ms":79.61,"p95_ms":79.77,"max_ms":79.79,"jitter_ms":0.37,"sent":2,"received":2,"packet_loss_pct":0.00},
  "download": {"mbps":0.70,"peak_mbps":3.80,"bytes":69206,"elapsed_s":1.01},
  "upload": {"mbps":11.72,"peak_mbps":57.40,"bytes":1113931,"elapsed_s":1.01}
}
```

## How Measurement Works

By default, tests run against **Cloudflare's public speed test endpoints**:

1. **Metadata** — fetches `/cdn-cgi/trace` and `/meta` (bounded response size) and merges available fields (`ip`, `isp`, `city`, `region`, `country`, `colo`).
2. **Latency** — warms up a single HTTPS connection, then sends keep-alive `GET /__down?bytes=0` probes, computing `STARTTRANSFER - PRETRANSFER` RTT and subtracting `Server-Timing: cfRequestDuration` when present.
3. **Download** — saturates parallel `GET /__down?bytes=<chunk>` streams (distributed across `t0`–`t3.speed.cloudflare.com` when using the default endpoint) and samples throughput every ~100ms.
4. **Upload** — saturates parallel `POST /__up?bytes=<chunk>` streams from a single static zero-filled buffer (avoiding per-chunk allocations) and samples throughput every ~100ms.

For download and upload, the reported steady-state Mbps skips the initial TCP slow-start warmup (first 20% of the phase, capped at 1.5s) when enough steady-state samples exist.

## Architecture & Project Layout

```text
CMakeLists.txt          FetchContent dependencies and targets
CMakePresets.json       debug (ASan+UBSan) and release Ninja presets
.clang-tidy             Static analysis configuration
src/
  core/
    domain.hpp          Immutable value types, Msg variant, Model, AppError
    parse.hpp/.cpp      Endpoint, trace, meta JSON & Server-Timing parsers
    metrics.hpp/.cpp    Latency/transfer analytics, sparkline resampling, JSON formatter
    state.hpp/.cpp      Pure Elm initial_model() and update(Model, const Msg&) -> Model
    network.hpp/.cpp    RAII libcurl (curl_multi) runner with std::stop_token cancellation
  ffi/
    speedtest_c.h       C ABI header exposing core, model, and runner to foreign frontends
    speedtest_c.cpp     Exception-safe C++ bridge implementing speedtest_c.h
  cli/
    cli.hpp/.cpp        CLI options, argument parser, help/summary formatters, progress bar
    view.hpp/.cpp       Pure FTXUI render_tui(const Model&)
    app.hpp/.cpp        FTXUI ScreenInteractive loop, worker dispatch, and CLI/JSON runner
    main.cpp            Entry point chaining parse_cli() into run_app()
crates/
  speedtest-core/       Safe Rust wrapper crate built over speedtest_ffi via CMake
  speedtest-gui/        Native GPU-accelerated desktop app (sp-gui) built with Rust + GPUI
tests/
  test_main.cpp         Catch2 unit tests for core, CLI, and 80×24 TUI rendering
```

The library targets form a strict DAG:
- `speedtest_core` — pure value types, parsers, analytics, and Elm state machine (zero third-party deps, zero I/O)
- `speedtest_network` — `libcurl` multi-stream runner (`PUBLIC speedtest_core`, `PRIVATE CURL::libcurl`)
- `speedtest_ffi` — C ABI bridge (`PUBLIC speedtest_core`, `PRIVATE speedtest_network`, no FTXUI)
- `speedtest_ui` — CLI/TUI frontend (`PUBLIC speedtest_core ftxui::dom ftxui::screen`, `PRIVATE speedtest_network ftxui::component`)
- `sp` — thin CLI/TUI executable linking `speedtest_ui`

### Rust GPUI Desktop GUI

```bash
# Build everything (C++ release + Rust release) via Makefile
make

# Or run tests, lints, formatting checks, or launch targets
make test
make lint
make fmt-check
make run-cli
make run-tui
make run-gui

# Or invoke Cargo directly
cargo test -p speedtest-core
cargo run -p speedtest-gui
```

`crates/speedtest-core/build.rs` builds `speedtest_ffi` with `-DSPEEDTEST_BUILD_CLI=OFF -DBUILD_TESTING=OFF` so the GUI never pulls in FTXUI or Catch2. When `build/release/_deps/curl-src` or `build/debug/_deps/curl-src` already exists, it is reused automatically.

GUI controls: `R` / `Enter` rerun, `G` toggle Split/Overlay throughput view, `S` toggle settings (presets, endpoint URL, pings, streams, duration), `Esc` cancel/close settings.
