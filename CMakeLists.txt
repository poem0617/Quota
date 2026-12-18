cmake_minimum_required(VERSION 3.24)
if(POLICY CMP0091)
    cmake_policy(SET CMP0091 NEW)
endif()
project(Quota LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

if(WIN32)
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

option(QUOTA_BUILD_GUI "Build the Windows GUI executable (Quota.exe)" ${WIN32})
option(QUOTA_BUILD_TESTS "Build C++ unit tests" ON)

# Approvals submodule (also supports standalone CMake build & CTest per Guide.md)
add_subdirectory(approvals)

# Portable OTLP local receiver & 7-day token aggregator
add_library(quota_otlp STATIC
    src/otlp_receiver.cpp
)
target_include_directories(quota_otlp PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
if(WIN32)
    target_link_libraries(quota_otlp PRIVATE ws2_32 bcrypt)
else()
    find_package(Threads REQUIRED)
    target_link_libraries(quota_otlp PRIVATE Threads::Threads)
endif()
if(MSVC)
    target_compile_options(quota_otlp PRIVATE /W4 /utf-8 /permissive-)
else()
    target_compile_options(quota_otlp PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Portable provider collectors, prefs store & UI state serializer
add_library(quota_providers STATIC
    src/providers.cpp
    src/prefs_store.cpp
)
target_include_directories(quota_providers PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(quota_providers PUBLIC quota_otlp)
if(WIN32)
    target_link_libraries(quota_providers PRIVATE winhttp advapi32)
endif()
if(MSVC)
    target_compile_options(quota_providers PRIVATE /W4 /utf-8 /permissive-)
else()
    target_compile_options(quota_providers PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(QUOTA_BUILD_TESTS)
    enable_testing()
    add_executable(otlp_test tests/otlp_test.cpp)
    target_link_libraries(otlp_test PRIVATE quota_otlp)
    if(WIN32)
        target_link_libraries(otlp_test PRIVATE ws2_32)
    endif()
    add_test(NAME otlp_test COMMAND otlp_test)

    add_executable(providers_test tests/providers_test.cpp)
    target_link_libraries(providers_test PRIVATE quota_providers)
    add_test(NAME providers_test COMMAND providers_test)

    add_executable(prefs_test tests/prefs_test.cpp)
    target_link_libraries(prefs_test PRIVATE quota_providers)
    add_test(NAME prefs_test COMMAND prefs_test)
endif()

if(QUOTA_BUILD_GUI)
    if(NOT WIN32)
        message(FATAL_ERROR "Quota GUI target requires Windows (Win32 + WebView2 + DXGI).")
    endif()

    set(WEBVIEW2_SDK_DIR "${CMAKE_BINARY_DIR}/deps/webview2" CACHE PATH "Path to extracted Microsoft.Web.WebView2 NuGet package")
    set(NLOHMANN_JSON_INCLUDE_DIR "${CMAKE_BINARY_DIR}/deps/nlohmann_json/include" CACHE PATH "Path to nlohmann/json include directory")

    add_executable(Quota WIN32
        src/main.cpp
        src/app_window.cpp
        src/glass_capture.cpp
        resources/Quota.rc
    )

    target_include_directories(Quota PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${WEBVIEW2_SDK_DIR}/build/native/include"
        "${NLOHMANN_JSON_INCLUDE_DIR}"
    )

    target_link_libraries(Quota PRIVATE
        quota_approvals
        quota_otlp
        quota_providers
        "${WEBVIEW2_SDK_DIR}/build/native/x64/WebView2LoaderStatic.lib"
        user32
        shell32
        gdi32
        ole32
        oleaut32
        advapi32
        dwmapi
        wtsapi32
        winhttp
        ws2_32
        bcrypt
        dxgi
        d3d11
        shcore
    )

    target_compile_definitions(Quota PRIVATE
        UNICODE
        _UNICODE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
    )

    if(MSVC)
        target_compile_options(Quota PRIVATE /W4 /utf-8 /permissive-)
        # Manifest is embedded via resources/Quota.rc
        target_link_options(Quota PRIVATE /MANIFEST:NO)
    endif()
endif()
