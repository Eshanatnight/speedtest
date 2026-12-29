# Build C++ CLI/TUI/FFI targets and Rust GPUI GUI workspace.
# Pass CARGO_FLAGS=--offline for offline builds.

CMAKE ?= cmake
CTEST ?= ctest
CARGO ?= cargo
CARGO_FLAGS ?=
CLANG_FORMAT ?= clang-format
CLANG_TIDY ?= clang-tidy

CPP_SOURCES := $(shell find src tests -type f \( -name '*.cpp' -o -name '*.hpp' \))

.DEFAULT_GOAL := all

.PHONY: all release debug \
        cpp cpp-debug \
        rust rust-debug \
        run-cli run-tui run-gui \
        test test-cpp test-cpp-debug test-rust \
        lint lint-cpp lint-rust \
        fmt fmt-check \
        clean help

all: release ## Build C++ and Rust targets in release mode (default)

release: cpp rust ## Build C++ and Rust targets in release mode

debug: cpp-debug rust-debug ## Build C++ and Rust targets in debug mode

cpp: ## Configure and build C++ targets (release)
	$(CMAKE) --preset release
	$(CMAKE) --build --preset release

cpp-debug: ## Configure and build C++ targets (debug, ASan + UBSan)
	$(CMAKE) --preset debug
	$(CMAKE) --build --preset debug

rust: cpp ## Build Rust workspace (release)
	$(CARGO) build --release $(CARGO_FLAGS)

rust-debug: cpp-debug ## Build Rust workspace (debug)
	$(CARGO) build $(CARGO_FLAGS)

run-cli: cpp ## Build and run the C++ CLI (sp)
	./build/release/sp

run-tui: cpp ## Build and run the C++ TUI (sp --tui)
	./build/release/sp --tui

run-gui: rust ## Build and run the Rust GPUI desktop app (sp-gui)
	./target/release/sp-gui

test: test-cpp test-rust ## Run C++ and Rust test suites (release)

test-cpp: cpp ## Run C++ Catch2 unit tests (release)
	$(CTEST) --preset release --output-on-failure

test-cpp-debug: cpp-debug ## Run C++ Catch2 unit tests (debug, ASan + UBSan)
	$(CTEST) --preset debug --output-on-failure

test-rust: cpp ## Run Rust unit tests
	$(CARGO) test $(CARGO_FLAGS)

lint: lint-cpp lint-rust ## Run clang-tidy and cargo clippy

lint-cpp: cpp ## Run clang-tidy on C++ core, CLI, and FFI sources
	$(CLANG_TIDY) -p build/release src/core/*.cpp src/cli/*.cpp src/ffi/*.cpp

lint-rust: cpp ## Run cargo clippy with warnings as errors
	$(CARGO) clippy --all-targets $(CARGO_FLAGS) -- -D warnings

fmt: ## Format C++ and Rust sources
	$(CLANG_FORMAT) -i $(CPP_SOURCES)
	$(CARGO) fmt --all

fmt-check: ## Check C++ and Rust formatting without modifying files
	$(CLANG_FORMAT) --dry-run --Werror $(CPP_SOURCES)
	$(CARGO) fmt --all -- --check

clean: ## Remove C++ and Rust build artifacts
	rm -rf build target

help: ## Show available targets
	@awk 'BEGIN {FS = ":.*## "} /^[a-zA-Z0-9_-]+:.*## / {printf "  %-16s %s\n", $$1, $$2}' $(MAKEFILE_LIST)
