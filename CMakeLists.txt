cmake_minimum_required(VERSION 3.24)
project(Quota LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

option(QUOTA_BUILD_GUI "Build the Windows GUI executable (Quota.exe)" ${WIN32})

# Approvals submodule (also supports standalone CMake build & CTest per Guide.md)
add_subdirectory(approvals)

if(QUOTA_BUILD_GUI)
    if(NOT WIN32)
        message(FATAL_ERROR "Quota GUI target requires Windows (Win32 + WebView2 + DXGI).")
    endif()

    set(WEBVIEW2_SDK_DIR "${CMAKE_BINARY_DIR}/deps/webview2" CACHE PATH "Path to extracted Microsoft.Web.WebView2 NuGet package")
    set(NLOHMANN_JSON_INCLUDE_DIR "${CMAKE_BINARY_DIR}/deps/nlohmann_json/include" CACHE PATH "Path to nlohmann/json include directory")

    add_executable(Quota WIN32
        src/main.cpp
        src/app_window.cpp
        src/providers.cpp
        src/otlp_receiver.cpp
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
