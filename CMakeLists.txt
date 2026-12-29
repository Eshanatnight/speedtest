cmake_minimum_required(VERSION 3.25)

project(speedtest VERSION 0.1.0 LANGUAGES C CXX)

include(FetchContent)

option(BUILD_TESTING "Build unit tests" ON)
option(SPEEDTEST_BUILD_CLI "Build the C++ CLI/TUI executable and FTXUI UI library" ON)
option(SPEEDTEST_BUILD_FFI "Build the C ABI bridge library (speedtest_ffi)" ON)
option(SPEEDTEST_ENABLE_SANITIZERS "Enable ASan and UBSan" OFF)
option(SPEEDTEST_WERROR "Treat compiler warnings as errors" ON)

# --- Dependencies via FetchContent ---

set(SPEEDTEST_FETCH_DEPS curl)

if(SPEEDTEST_BUILD_CLI)
    # FTXUI v7 (declarative functional TUI)
    set(FTXUI_BUILD_DOCS OFF CACHE BOOL "" FORCE)
    set(FTXUI_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(FTXUI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(FTXUI_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(
        ftxui
        URL https://github.com/ArthurSonzogni/FTXUI/archive/refs/tags/v7.0.3.tar.gz
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    list(PREPEND SPEEDTEST_FETCH_DEPS ftxui)
endif()

# libcurl (HTTP/HTTPS-only static build)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(BUILD_CURL_EXE OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING_SAVED ${BUILD_TESTING})
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(HTTP_ONLY ON CACHE BOOL "" FORCE)
if(WIN32)
    set(CURL_USE_SCHANNEL ON CACHE BOOL "" FORCE)
    set(CURL_USE_OPENSSL OFF CACHE BOOL "" FORCE)
else()
    set(CURL_USE_OPENSSL ON CACHE BOOL "" FORCE)
endif()
set(CURL_DISABLE_INSTALL ON CACHE BOOL "" FORCE)
set(CURL_USE_LIBPSL OFF CACHE BOOL "" FORCE)
set(CURL_USE_LIBSSH2 OFF CACHE BOOL "" FORCE)
set(CURL_USE_LIBIDN2 OFF CACHE BOOL "" FORCE)
set(CURL_USE_GSASL OFF CACHE BOOL "" FORCE)
set(CURL_USE_GSSAPI OFF CACHE BOOL "" FORCE)
set(CURL_BROTLI OFF CACHE BOOL "" FORCE)
set(CURL_ZSTD OFF CACHE BOOL "" FORCE)
set(CURL_ENABLE_EXPORT_TARGET OFF CACHE BOOL "" FORCE)
set(ENABLE_CURL_MANUAL OFF CACHE BOOL "" FORCE)
set(USE_LIBIDN2 OFF CACHE BOOL "" FORCE)
set(USE_NGHTTP2 OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    curl
    URL https://github.com/curl/curl/releases/download/curl-8_24_0/curl-8.24.0.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)

FetchContent_MakeAvailable(${SPEEDTEST_FETCH_DEPS})

set(BUILD_TESTING ${BUILD_TESTING_SAVED} CACHE BOOL "Build unit tests" FORCE)

if(BUILD_TESTING AND SPEEDTEST_BUILD_CLI)
    FetchContent_Declare(
        Catch2
        URL https://github.com/catchorg/Catch2/archive/refs/tags/v3.16.1.tar.gz
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(Catch2)
    # Match speedtest_tests' C++ standard so Catch2 compiles C++17+ StringMaker
    # specializations (e.g. std::string_view) instead of defaulting to cxx_std_14 on MSVC.
    target_compile_features(Catch2 PUBLIC cxx_std_23)
endif()

# --- Project targets ---

if(MSVC)
    set(SPEEDTEST_WARNINGS
        /W4
        /permissive-
        /utf-8
    )
    if(SPEEDTEST_WERROR)
        list(APPEND SPEEDTEST_WARNINGS /WX)
    endif()
else()
    set(SPEEDTEST_WARNINGS
        -Wall
        -Wextra
        -Wpedantic
        -Wshadow
        -Wnon-virtual-dtor
        -Wold-style-cast
        -Wcast-align
        -Wunused
        -Woverloaded-virtual
        -Wconversion
        -Wsign-conversion
        -Wdouble-promotion
        -Wmisleading-indentation
        -Wnull-dereference
        -Wformat=2
        -Wimplicit-fallthrough
    )

    if(SPEEDTEST_WERROR)
        list(APPEND SPEEDTEST_WARNINGS -Werror)
    endif()

    if(SPEEDTEST_ENABLE_SANITIZERS)
        set(SPEEDTEST_SANITIZER_FLAGS -fsanitize=address,undefined -fno-omit-frame-pointer)
        set(SPEEDTEST_SANITIZER_LINKS -fsanitize=address,undefined)
    endif()
endif()

add_library(speedtest_core STATIC
    src/core/parse.cpp
    src/core/metrics.cpp
    src/core/state.cpp
)

target_include_directories(speedtest_core PUBLIC src)
if(WIN32)
    target_compile_definitions(speedtest_core PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
target_compile_features(speedtest_core PUBLIC cxx_std_23)
set_target_properties(speedtest_core PROPERTIES CXX_EXTENSIONS OFF)
target_compile_options(speedtest_core PRIVATE ${SPEEDTEST_WARNINGS} ${SPEEDTEST_SANITIZER_FLAGS})
target_link_options(speedtest_core PUBLIC ${SPEEDTEST_SANITIZER_LINKS})

add_library(speedtest_network STATIC
    src/core/network.cpp
)

target_compile_features(speedtest_network PUBLIC cxx_std_23)
set_target_properties(speedtest_network PROPERTIES CXX_EXTENSIONS OFF)
target_compile_options(speedtest_network PRIVATE ${SPEEDTEST_WARNINGS} ${SPEEDTEST_SANITIZER_FLAGS})
target_link_libraries(speedtest_network
    PUBLIC
        speedtest_core
    PRIVATE
        CURL::libcurl
)

if(SPEEDTEST_BUILD_FFI)
    add_library(speedtest_ffi STATIC
        src/ffi/speedtest_c.cpp
    )

    target_compile_features(speedtest_ffi PUBLIC cxx_std_23)
    set_target_properties(speedtest_ffi PROPERTIES CXX_EXTENSIONS OFF)
    target_compile_options(speedtest_ffi PRIVATE ${SPEEDTEST_WARNINGS} ${SPEEDTEST_SANITIZER_FLAGS})
    target_link_libraries(speedtest_ffi
        PUBLIC
            speedtest_core
        PRIVATE
            speedtest_network
    )
endif()

if(SPEEDTEST_BUILD_CLI)
    add_library(speedtest_ui STATIC
        src/cli/cli.cpp
        src/cli/storage.cpp
        src/cli/view.cpp
        src/cli/app.cpp
    )

    target_compile_features(speedtest_ui PUBLIC cxx_std_23)
    set_target_properties(speedtest_ui PROPERTIES CXX_EXTENSIONS OFF)
    target_compile_options(speedtest_ui PRIVATE ${SPEEDTEST_WARNINGS} ${SPEEDTEST_SANITIZER_FLAGS})
    target_link_libraries(speedtest_ui
        PUBLIC
            speedtest_core
            ftxui::dom
            ftxui::screen
        PRIVATE
            speedtest_network
            ftxui::component
    )

    add_executable(sp src/cli/main.cpp)
    target_compile_features(sp PRIVATE cxx_std_23)
    set_target_properties(sp PROPERTIES CXX_EXTENSIONS OFF)
    target_compile_options(sp PRIVATE ${SPEEDTEST_WARNINGS} ${SPEEDTEST_SANITIZER_FLAGS})
    target_link_libraries(sp PRIVATE speedtest_ui)

    if(BUILD_TESTING)
        enable_testing()
        include(CTest)
        include(Catch)

        add_executable(speedtest_tests tests/test_main.cpp)
        target_compile_features(speedtest_tests PRIVATE cxx_std_23)
        set_target_properties(speedtest_tests PROPERTIES CXX_EXTENSIONS OFF)
        target_compile_options(speedtest_tests PRIVATE ${SPEEDTEST_WARNINGS} ${SPEEDTEST_SANITIZER_FLAGS})
        # Catch2 TEST_CASE expands __COUNTER__, which triggers -Wc2y-extensions on Clang 23.
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
            target_compile_options(speedtest_tests PRIVATE -Wno-c2y-extensions)
        endif()
        target_link_libraries(speedtest_tests PRIVATE speedtest_ui Catch2::Catch2WithMain)
        catch_discover_tests(speedtest_tests)
    endif()
endif()
